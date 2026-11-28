#!/usr/bin/env python3
"""
Ultra-Fast UDP Stream Receiver for VeloNet / xUDP OBS Plugin
============================================================
Features:
  1. UDP Packet Reassembly (single-packet + multi-fragment with fast timeout).
  2. Decoupled Architecture: Ingestion thread with 8MB+ SO_RCVBUF.
  3. Size-1 Latest-Frame Queue to guarantee zero queue latency (no stale frames).
  4. Hardware/SIMD TurboJPEG decompression via ctypes (fallback to cv2.imdecode).
  5. Windows 1ms high-precision timer resolution optimization (timeBeginPeriod).
  6. Real-time stats display (FPS, Frame Time, Latency, Drops, Bitrate).
"""

import argparse
import atexit
import ctypes
import os
import socket
import struct
import sys
import threading
import time
from pathlib import Path
from typing import Any

import cv2
import numpy as np

# ============================================================================
# 1. WINDOWS HIGH-PRECISION TIMER & THREAD PRIORITY
# ============================================================================


class WindowsTimer:
    """Configures Windows multimedia timer resolution to 1ms."""

    def __init__(self, period_ms: int = 1):
        self.period_ms = period_ms
        self._active = False
        self._winmm = None

    def enable(self) -> bool:
        if sys.platform == "win32":
            try:
                self._winmm = ctypes.windll.winmm
                res = self._winmm.timeBeginPeriod(self.period_ms)
                if res == 0:
                    self._active = True
                    return True
            except Exception:
                pass
        return False

    def disable(self) -> None:
        if self._active and self._winmm is not None:
            try:
                self._winmm.timeEndPeriod(self.period_ms)
                self._active = False
            except Exception:
                pass

    def __enter__(self):
        self.enable()
        return self

    def __exit__(self, exc_type, exc_val, exc_tb):
        self.disable()


def set_high_thread_priority() -> bool:
    """Sets current thread priority to THREAD_PRIORITY_HIGHEST on Windows."""
    if sys.platform == "win32":
        try:
            k32 = ctypes.windll.kernel32
            k32.GetCurrentThread.restype = ctypes.c_void_p
            k32.SetThreadPriority.argtypes = [ctypes.c_void_p, ctypes.c_int]
            k32.SetThreadPriority.restype = ctypes.c_int
            # THREAD_PRIORITY_HIGHEST = 2
            res = k32.SetThreadPriority(k32.GetCurrentThread(), 2)
            return res != 0
        except Exception:
            pass
    return False


# ============================================================================
# 2. TURBOJPEG DECODER (CTYPES BINDING WITH OPENCV FALLBACK)
# ============================================================================


def find_turbojpeg_dll() -> str | None:
    """Finds turbojpeg.dll in standard project directories or system paths."""
    base_dir = Path(__file__).resolve().parent
    search_paths = [
        base_dir / "bin" / "64bit" / "turbojpeg.dll",
        base_dir / "obs-plugins" / "64bit" / "turbojpeg.dll",
        base_dir / "turbojpeg.dll",
        Path(r"C:\Program Files\obs-studio\bin\64bit\turbojpeg.dll"),
        Path(r"C:\libjpeg-turbo64\bin\turbojpeg.dll"),
        Path(r"C:\libjpeg-turbo\bin\turbojpeg.dll"),
    ]
    for path in search_paths:
        if path.is_file():
            return str(path)
    return None


class FastJPEGDecoder:
    """High-speed JPEG decoder using TurboJPEG DLL with automatic OpenCV fallback."""

    TJPF_BGR = 1  # BGR pixel format matching OpenCV default

    def __init__(
        self,
        dll_path: str | None = None,
        force_opencv: bool = False,
        require_turbojpeg: bool = False,
    ):
        self.force_opencv = force_opencv
        self._tj_handle = None
        self._tj_dll = None
        self.backend = "OpenCV (imdecode)"
        self.decode_count = 0
        self.error_count = 0

        if not self.force_opencv:
            if dll_path is None:
                dll_path = find_turbojpeg_dll()

            if dll_path and os.path.isfile(dll_path):
                try:
                    self._init_turbojpeg(dll_path)
                    self.backend = f"TurboJPEG ({Path(dll_path).name})"
                except Exception as e:
                    self._tj_handle = None
                    self._tj_dll = None
                    if require_turbojpeg:
                        raise RuntimeError(
                            f"TurboJPEG required (--decoder turbojpeg) but init failed: {e}"
                        ) from e
                    self.backend = f"OpenCV (TurboJPEG init failed: {e})"
            elif require_turbojpeg:
                raise RuntimeError(
                    "TurboJPEG required (--decoder turbojpeg) but turbojpeg.dll was not found."
                )

    def _init_turbojpeg(self, dll_path: str):
        self._tj_dll = ctypes.CDLL(dll_path)

        # Explicitly configure function prototypes for 64-bit pointer safety
        self._tj_dll.tjInitDecompress.restype = ctypes.c_void_p
        self._tj_dll.tjInitDecompress.argtypes = []

        self._tj_dll.tjDecompressHeader3.restype = ctypes.c_int
        self._tj_dll.tjDecompressHeader3.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_ulong,
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
        ]

        self._tj_dll.tjDecompress2.restype = ctypes.c_int
        self._tj_dll.tjDecompress2.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_ulong,
            ctypes.c_void_p,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_int,
        ]

        self._tj_dll.tjDestroy.restype = ctypes.c_int
        self._tj_dll.tjDestroy.argtypes = [ctypes.c_void_p]

        self._tj_dll.tjGetErrorStr2.restype = ctypes.c_char_p
        self._tj_dll.tjGetErrorStr2.argtypes = [ctypes.c_void_p]

        self._tj_handle = self._tj_dll.tjInitDecompress()
        if not self._tj_handle:
            raise RuntimeError("tjInitDecompress returned null handle")

    def decode(self, jpeg_bytes: bytes) -> np.ndarray | None:
        """Decodes raw JPEG bytes into a BGR numpy uint8 image."""
        if not jpeg_bytes:
            return None

        # TurboJPEG fast path
        if self._tj_handle is not None:
            try:
                w = ctypes.c_int()
                h = ctypes.c_int()
                subsamp = ctypes.c_int()
                colorspace = ctypes.c_int()
                buf_len = len(jpeg_bytes)

                res = self._tj_dll.tjDecompressHeader3(
                    self._tj_handle,
                    jpeg_bytes,
                    buf_len,
                    ctypes.byref(w),
                    ctypes.byref(h),
                    ctypes.byref(subsamp),
                    ctypes.byref(colorspace),
                )

                if res == 0 and 0 < w.value <= 10000 and 0 < h.value <= 10000:
                    out = np.empty((h.value, w.value, 3), dtype=np.uint8)
                    ret = self._tj_dll.tjDecompress2(
                        self._tj_handle,
                        jpeg_bytes,
                        buf_len,
                        out.ctypes.data,
                        w.value,
                        0,  # pitch = 0 (auto width * 3)
                        h.value,
                        self.TJPF_BGR,
                        0,  # flags
                    )
                    if ret == 0:
                        self.decode_count += 1
                        return out

            except Exception:
                pass  # Fall through to OpenCV fallback

        # Fallback to OpenCV imdecode
        try:
            arr = np.frombuffer(jpeg_bytes, dtype=np.uint8)
            img = cv2.imdecode(arr, cv2.IMREAD_COLOR)
            if img is not None:
                self.decode_count += 1
                return img
        except Exception:
            pass

        self.error_count += 1
        return None

    def close(self):
        if self._tj_handle and self._tj_dll:
            try:
                self._tj_dll.tjDestroy(self._tj_handle)
            except Exception:
                pass
            self._tj_handle = None

    def __del__(self):
        self.close()


# ============================================================================
# 3. UDP PACKET REASSEMBLER
# ============================================================================


class FrameReassembler:
    """
    Handles UDP packet reassembly for:
      - Single-packet frames (JPEG SOI \\xFF\\xD8, <= 65000 bytes)
      - Fragmented frames (8-byte header: total_size, frag_idx, total_frags)
    Discards incomplete / stale frames with a fast timeout (default: 5ms for 144 FPS).
    """

    def __init__(self, timeout_sec: float = 0.005):
        self.timeout_sec = timeout_sec
        self.dropped_frames = 0
        self.completed_frames = 0
        self._cur_total_size = 0
        self._cur_total_frags = 0
        self._fragments: dict[int, bytes] = {}
        self._start_time = 0.0

    def reset_assembly(self, mark_dropped: bool = False):
        if mark_dropped and self._fragments:
            self.dropped_frames += 1
        self._fragments.clear()
        self._cur_total_size = 0
        self._cur_total_frags = 0
        self._start_time = 0.0

    def process_packet(
        self, data: bytes, now: float | None = None
    ) -> bytes | None:
        """
        Processes an incoming UDP packet. Returns complete JPEG bytes if a frame
        was completed, or None if packet was a partial fragment or invalid.
        """
        if not data or len(data) < 2:
            return None

        if now is None:
            now = time.perf_counter()

        # Check timeout on any active incomplete assembly
        if self._fragments and (now - self._start_time > self.timeout_sec):
            self.reset_assembly(mark_dropped=True)

        # Distinguish between fragmented packet and single-packet frame.
        # Header (8B): [total_size (4B)] [frag_idx (2B)] [total_frags (2B)].
        # In OBS plugin, total_size is > 65000 and total_frags > 1.
        is_fragment = False
        if len(data) >= 8:
            total_size, frag_idx, total_frags = struct.unpack_from("<IHH", data)
            if (
                65000 < total_size < 10_000_000
                and 1 < total_frags <= 1000
                and frag_idx < total_frags
            ):
                is_fragment = True

        # Case 1: Unfragmented single-packet JPEG frame
        if not is_fragment:
            if data.startswith(b"\xff\xd8"):
                if self._fragments:
                    # New full frame arrived while prior fragmented frame pending
                    self.reset_assembly(mark_dropped=True)
                self.completed_frames += 1
                return data
            return None

        # Case 2: Fragmented packet
        payload = data[8:]
        if not payload or len(payload) > total_size:
            self.dropped_frames += 1
            return None

        # If different frame arrived or this fragment already seen
        if self._fragments:
            if (
                total_size != self._cur_total_size
                or total_frags != self._cur_total_frags
                or frag_idx in self._fragments
            ):
                self.reset_assembly(mark_dropped=True)

        # Initialize assembly state for new frame
        if not self._fragments:
            self._cur_total_size = total_size
            self._cur_total_frags = total_frags
            self._start_time = now
            self._cur_bytes = 0

        if getattr(self, "_cur_bytes", 0) + len(payload) > total_size:
            self.reset_assembly(mark_dropped=True)
            return None

        self._fragments[frag_idx] = payload
        self._cur_bytes = getattr(self, "_cur_bytes", 0) + len(payload)

        # Check if all fragments have arrived
        if len(self._fragments) == self._cur_total_frags:
            frame_data = b"".join(
                self._fragments[i] for i in range(self._cur_total_frags)
            )
            self.reset_assembly(mark_dropped=False)

            if len(frame_data) == total_size and frame_data.startswith(b"\xff\xd8"):
                self.completed_frames += 1
                return frame_data
            else:
                self.dropped_frames += 1
                return None

        return None


# ============================================================================
# 4. SIZE-1 LATEST-FRAME QUEUE (ZERO QUEUE LATENCY)
# ============================================================================


class LatestFrameQueue:
    """
    Thread-safe size-1 latest-frame slot with Condition signaling.
    Guarantees that the consumer always receives the freshest frame without
    TOCTOU drops. If multiple frames arrive before the consumer reads, older
    frames are overwritten immediately to eliminate pipeline latency lag.
    """

    def __init__(self):
        self._item: tuple[bytes, float, int] | None = None
        self._cond = threading.Condition()
        self.total_enqueued = 0
        self.dropped_unconsumed = 0

    def put(self, item: tuple[bytes, float, int]):
        """Puts a new frame tuple (raw_jpeg, recv_timestamp, frame_id)."""
        with self._cond:
            if self._item is not None:
                self.dropped_unconsumed += 1
            self._item = item
            self.total_enqueued += 1
            self._cond.notify()

    def get(
        self, timeout: float | None = None
    ) -> tuple[bytes, float, int] | None:
        """
        Retrieves the latest available frame, waiting up to `timeout` seconds.
        Returns None if timeout expires without a new frame.
        """
        with self._cond:
            if self._item is None:
                if not self._cond.wait(timeout=timeout):
                    return None
                if self._item is None:
                    return None
            item = self._item
            self._item = None
            return item

    def get_nowait(self) -> tuple[bytes, float, int] | None:
        """Retrieves latest frame without waiting. Returns None if empty."""
        with self._cond:
            item = self._item
            self._item = None
            return item


# ============================================================================
# 5. HIGH-PRIORITY NETWORK INGESTION THREAD & RECEIVER
# ============================================================================


class UltraFastReceiver:
    """
    Decoupled UDP stream receiver:
      - Dedicated ingestion thread with 8MB+ SO_RCVBUF and highest thread priority.
      - UDP packet reassembly with sub-10ms timeout.
      - Size-1 queue ensuring 0 queue latency.
      - Integrated TurboJPEG decoding.
    """

    def __init__(
        self,
        port: int = 5000,
        host: str = "0.0.0.0",
        rcvbuf_mb: int = 8,
        reassembly_timeout: float = 0.005,
        force_opencv: bool = False,
        require_turbojpeg: bool = False,
        turbojpeg_dll: str | None = None,
    ):
        self.port = port
        self.host = host
        self.rcvbuf_bytes = rcvbuf_mb * 1024 * 1024
        self.reassembly_timeout = reassembly_timeout

        self._running = False
        self._sock: socket.socket | None = None
        self._thread: threading.Thread | None = None

        self.reassembler = FrameReassembler(timeout_sec=self.reassembly_timeout)
        self.queue = LatestFrameQueue()
        self.decoder = FastJPEGDecoder(
            dll_path=turbojpeg_dll,
            force_opencv=force_opencv,
            require_turbojpeg=require_turbojpeg,
        )

        # Metrics
        self.packets_received = 0
        self.bytes_received = 0
        self.frames_ingested = 0
        self.last_sender_addr: tuple[str, int] | None = None
        self._start_time = 0.0

    def start(self):
        """Starts the high-priority UDP network ingestion thread."""
        if self._running:
            return

        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            self._sock.setsockopt(
                socket.SOL_SOCKET, socket.SO_RCVBUF, self.rcvbuf_bytes
            )
        except Exception as e:
            print(f"[!] Warning: Failed to set SO_RCVBUF: {e}")

        try:
            self._sock.bind((self.host, self.port))
        except OSError as e:
            self._sock.close()
            self._sock = None
            raise OSError(
                f"Cannot bind UDP {self.host}:{self.port} ({e}). "
                f"Close CVM-Ultimate or any other app using port {self.port} first."
            ) from e
        self._sock.settimeout(0.2)  # Periodic timeout for clean thread exit

        self._running = True
        self._start_time = time.perf_counter()
        self._thread = threading.Thread(
            target=self._ingestion_loop, name="UDPIngestionWorker", daemon=True
        )
        self._thread.start()

    def _ingestion_loop(self):
        """High-priority loop receiving UDP packets and feeding reassembler."""
        set_high_thread_priority()

        buf_size = 65535
        while self._running:
            try:
                data, addr = self._sock.recvfrom(buf_size)
                if not data:
                    continue

                now = time.perf_counter()
                self.packets_received += 1
                self.bytes_received += len(data)
                self.last_sender_addr = addr

                # Process packet through reassembler
                complete_frame = self.reassembler.process_packet(data, now=now)
                if complete_frame is not None:
                    self.frames_ingested += 1
                    self.queue.put((complete_frame, now, self.frames_ingested))

            except TimeoutError:
                continue
            except Exception as e:
                if self._running:
                    print(f"[!] Socket receive error: {e}")
                break

    def get_raw_frame(
        self, timeout: float | None = 0.05
    ) -> tuple[bytes, float, int] | None:
        """Returns (raw_jpeg_bytes, recv_timestamp, frame_id) or None."""
        return self.queue.get(timeout=timeout)

    def get_frame(
        self, timeout: float | None = 0.05
    ) -> tuple[np.ndarray | None, dict[str, Any]]:
        """
        Fetches the latest frame, decodes it with TurboJPEG/OpenCV, and returns
        (bgr_image, stats_dict).
        """
        item = self.get_raw_frame(timeout=timeout)
        if item is None:
            return None, self.get_stats()

        raw_bytes, recv_time, frame_id = item
        t0 = time.perf_counter()
        img = self.decoder.decode(raw_bytes)
        decode_time_ms = (time.perf_counter() - t0) * 1000.0
        e2e_latency_ms = (time.perf_counter() - recv_time) * 1000.0

        stats = self.get_stats()
        stats["frame_id"] = frame_id
        stats["decode_time_ms"] = decode_time_ms
        stats["e2e_latency_ms"] = e2e_latency_ms
        stats["frame_size_bytes"] = len(raw_bytes)
        if img is not None:
            stats["resolution"] = f"{img.shape[1]}x{img.shape[0]}"

        return img, stats

    def get_stats(self) -> dict[str, Any]:
        """Returns comprehensive real-time statistics."""
        elapsed = max(0.001, time.perf_counter() - self._start_time)
        return {
            "ingestion_frames": self.frames_ingested,
            "ingestion_fps": self.frames_ingested / elapsed if elapsed > 0 else 0.0,
            "packets_received": self.packets_received,
            "bytes_received": self.bytes_received,
            "bitrate_mbps": (self.bytes_received * 8.0) / (elapsed * 1_000_000.0),
            "reassembly_drops": self.reassembler.dropped_frames,
            "queue_drops": self.queue.dropped_unconsumed,
            "decoded_frames": self.decoder.decode_count,
            "decode_errors": self.decoder.error_count,
            "decoder_backend": self.decoder.backend,
            "sender": f"{self.last_sender_addr[0]}:{self.last_sender_addr[1]}"
            if self.last_sender_addr
            else "Waiting...",
        }

    def reset_stats(self):
        """Resets rolling ingestion/drop/bitrate counters cleanly."""
        self._start_time = time.perf_counter()
        self.packets_received = 0
        self.bytes_received = 0
        self.frames_ingested = 0
        self.reassembler.dropped_frames = 0
        self.queue.dropped_unconsumed = 0
        self.decoder.error_count = 0

    def stop(self):
        """Stops ingestion thread and closes socket."""
        self._running = False
        if self._thread and self._thread.is_alive():
            self._thread.join(timeout=1.0)
        if self._sock:
            try:
                self._sock.close()
            except Exception:
                pass
            self._sock = None
        self.decoder.close()

    def __enter__(self):
        self.start()
        return self

    def __exit__(self, exc_type, exc_val, exc_tb):
        self.stop()


# ============================================================================
# 6. HEADLESS BENCHMARK / GUI DISPLAY RUNNER
# ============================================================================


def draw_hud(frame: np.ndarray, stats_lines: list) -> np.ndarray:
    """Renders overlay HUD on the top-left of the frame."""
    _h, w = frame.shape[:2]
    box_w = min(w - 10, 240)
    line_h = 15
    box_h = len(stats_lines) * line_h + 12

    overlay = frame.copy()
    cv2.rectangle(overlay, (4, 4), (4 + box_w, 4 + box_h), (10, 10, 10), -1)
    cv2.addWeighted(overlay, 0.70, frame, 0.30, 0, frame)

    y = 17
    for line in stats_lines:
        cv2.putText(
            frame,
            line,
            (8, y),
            cv2.FONT_HERSHEY_SIMPLEX,
            0.36,
            (0, 255, 0),
            1,
            cv2.LINE_AA,
        )
        y += line_h

    return frame


def run_receiver(args):
    """Main CLI entrypoint running the receiver with real-time stats and GUI display."""
    timer = WindowsTimer(1)
    timer_ok = timer.enable()
    atexit.register(timer.disable)

    def log(msg: str):
        print(msg, flush=True)

    log("=================================================================")
    log("   xUDP-VeloNet Ultra-Fast Receiver v2.1 (144 FPS)")
    log("=================================================================")
    log(f"[*] Port: {args.port} | Bind: {args.host}")
    log(f"[*] Socket SO_RCVBUF: {args.rcvbuf} MB")
    log(f"[*] Reassembly Timeout: {args.timeout * 1000:.1f} ms")
    log(f"[*] Windows 1ms Timer: {'Active' if timer_ok else 'Unavailable'}")

    try:
        receiver = UltraFastReceiver(
            port=args.port,
            host=args.host,
            rcvbuf_mb=args.rcvbuf,
            reassembly_timeout=args.timeout,
            force_opencv=(args.decoder == "opencv"),
            require_turbojpeg=(args.decoder == "turbojpeg"),
        )
        receiver.start()
    except Exception as e:
        log(f"[!] Failed to start receiver: {e}")
        timer.disable()
        sys.exit(1)
    log(f"[*] Decoder backend: {receiver.decoder.backend}")
    log(f"[*] Waiting for UDP stream on port {args.port}...")
    if not args.headless:
        log("[*] Controls: 'q'/ESC: Quit | 'h': HUD | 's': Shot | 'r': Reset")

    show_hud = not args.no_hud
    window_name = "VeloNet Ultra-Fast Stream (144 FPS / Low-Latency)"

    # Rolling FPS tracker
    display_frame_count = 0
    t_start = time.perf_counter()
    last_log_time = t_start
    recent_frame_times = []

    try:
        while True:
            t0 = time.perf_counter()
            frame, stats = receiver.get_frame(timeout=0.05)

            if frame is None:
                # Still print periodic stats even when idle
                now = time.perf_counter()
                if now - last_log_time >= 2.0:
                    last_log_time = now
                    pkts = stats["packets_received"]
                    snd = stats["sender"]
                    log(
                        f"[*] Port {args.port} | Packets: {pkts} | Sender: {snd} "
                        f"(Check OBS Target IP/Port & Windows Firewall UDP {args.port})"
                    )
                continue

            display_frame_count += 1
            frame_dt = time.perf_counter() - t0
            recent_frame_times.append(frame_dt)
            if len(recent_frame_times) > 60:
                recent_frame_times.pop(0)

            now = time.perf_counter()
            display_fps = (
                len(recent_frame_times) / sum(recent_frame_times)
                if recent_frame_times
                else 0.0
            )

            # Periodic terminal stats log (every 1 second)
            if now - last_log_time >= 1.0:
                last_log_time = now
                i_fps = stats["ingestion_fps"]
                d_ms = stats.get("decode_time_ms", 0)
                e2e = stats.get("e2e_latency_ms", 0)
                n_drp = stats["reassembly_drops"]
                q_drp = stats["queue_drops"]
                br = stats["bitrate_mbps"]
                res_str = stats.get("resolution", "N/A")
                log(
                    f"[Stream] In:{i_fps:5.1f} | Out:{display_fps:5.1f} FPS | "
                    f"Dec:{d_ms:4.2f}ms | E2E:{e2e:4.2f}ms | "
                    f"Drops:[Net:{n_drp} Q:{q_drp}] | "
                    f"{br:4.1f} Mbps | {res_str}"
                )

            # Headless mode skips OpenCV GUI
            if args.headless:
                continue

            # Keep clean copy for screenshot before drawing HUD
            display_frame = frame

            # Draw HUD
            if show_hud:
                i_fps = stats["ingestion_fps"]
                d_ms = stats.get("decode_time_ms", 0)
                e2e = stats.get("e2e_latency_ms", 0)
                n_drp = stats["reassembly_drops"]
                q_drp = stats["queue_drops"]
                br = stats["bitrate_mbps"]
                backend = stats["decoder_backend"].split()[0]
                hud_lines = [
                    f"FPS: {display_fps:5.1f} (In: {i_fps:5.1f})",
                    f"Lat: {e2e:.2f}ms | Dec: {d_ms:.2f}ms",
                    f"Drops: Net {n_drp} | Q {q_drp} | {br:.1f}Mbps",
                    f"{stats.get('resolution', '')} | {backend}",
                ]
                display_frame = draw_hud(frame.copy(), hud_lines)

            cv2.imshow(window_name, display_frame)
            key = cv2.waitKey(1) & 0xFF
            if cv2.getWindowProperty(window_name, cv2.WND_PROP_VISIBLE) < 1:
                break
            if key in (ord("q"), 27):  # 'q' or ESC
                break
            elif key == ord("h"):
                show_hud = not show_hud
                log(f"[*] HUD toggled: {'ON' if show_hud else 'OFF'}")
            elif key == ord("s"):
                shot_name = f"screenshot_{int(time.time())}.png"
                cv2.imwrite(shot_name, frame)
                log(f"[+] Saved clean screenshot: {shot_name}")
            elif key == ord("r"):
                receiver.reset_stats()
                recent_frame_times.clear()
                log("[*] All stats counters (FPS, Bitrate, Drops) reset.")

    except KeyboardInterrupt:
        log("\n[*] Interrupted by user.")
    finally:
        receiver.stop()
        if not args.headless:
            cv2.destroyAllWindows()
        timer.disable()
        log("[*] Receiver stopped cleanly.")


def parse_args():
    parser = argparse.ArgumentParser(
        description="xUDP-VeloNet Ultra-Fast UDP Stream Receiver"
    )
    parser.add_argument(
        "--port",
        "-p",
        type=int,
        default=5000,
        help="UDP listening port (default: 5000)",
    )
    parser.add_argument(
        "--host",
        "-b",
        type=str,
        default="0.0.0.0",
        help="UDP bind IP address (default: 0.0.0.0)",
    )
    parser.add_argument(
        "--rcvbuf", type=int, default=8, help="Socket receive buffer in MB (default: 8)"
    )
    parser.add_argument(
        "--decoder",
        choices=["auto", "turbojpeg", "opencv"],
        default="auto",
        help="JPEG decoder backend",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=0.005,
        help="Reassembly timeout in seconds (default: 0.005 / 5ms for 144 FPS)",
    )
    parser.add_argument(
        "--no-hud", action="store_true", help="Disable on-screen HUD overlay"
    )
    parser.add_argument(
        "--headless",
        action="store_true",
        help="Run without GUI window for benchmarking",
    )
    return parser.parse_args()


if __name__ == "__main__":
    run_receiver(parse_args())
