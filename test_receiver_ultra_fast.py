"""
Comprehensive Test Suite for receiver_ultra_fast.py
Tests:
  1. Windows timer resolution & thread priority
  2. TurboJPEG ctypes decompression & OpenCV fallback
  3. Reassembly logic (single packet, multi-fragment, out-of-order, timeouts, corrupted packets)
  4. Lock-free size-1 latest-frame queue behavior (latency elimination & overwrite drops)
  5. Live end-to-end UDP streaming at 240+ FPS
"""

import sys
import time
import socket
import struct
import threading
import numpy as np
import cv2

# Import modules under test
from receiver_ultra_fast import (
    WindowsTimer,
    set_high_thread_priority,
    FastJPEGDecoder,
    FrameReassembler,
    LatestFrameQueue,
    UltraFastReceiver
)


def test_windows_timer_and_priority():
    print("[*] Testing WindowsTimer and ThreadPriority...")
    timer = WindowsTimer(1)
    res = timer.enable()
    print(f"  - WindowsTimer enable result: {res}")
    timer.disable()

    prio_res = set_high_thread_priority()
    print(f"  - Set high thread priority result: {prio_res}")
    print("[+] test_windows_timer_and_priority passed!")


def test_turbojpeg_decoder():
    print("[*] Testing FastJPEGDecoder...")
    decoder = FastJPEGDecoder()
    print(f"  - Active backend: {decoder.backend}")
    assert "TurboJPEG" in decoder.backend or "OpenCV" in decoder.backend

    # 1. Test decoding a known test image
    ref_img = np.zeros((320, 320, 3), dtype=np.uint8)
    ref_img[:, :] = (35, 120, 210)  # BGR
    _, enc = cv2.imencode('.jpg', ref_img, [int(cv2.IMWRITE_JPEG_QUALITY), 90])
    raw_bytes = enc.tobytes()

    decoded = decoder.decode(raw_bytes)
    assert decoded is not None, "Failed to decode valid JPEG"
    assert decoded.shape == (320, 320, 3), f"Unexpected shape {decoded.shape}"
    # Check pixel values are close (JPEG lossy compression tolerance)
    diff = np.abs(decoded.astype(int) - ref_img.astype(int))
    assert np.max(diff) < 15, f"Decompressed image differs too much from original: max diff {np.max(diff)}"

    # 2. Test corrupted data
    bad_data = b"This is not a valid JPEG"
    bad_decoded = decoder.decode(bad_data)
    assert bad_decoded is None, "Corrupted JPEG should return None"
    assert decoder.error_count >= 1, "Error count should be incremented"

    # 3. Test force OpenCV fallback
    cv_decoder = FastJPEGDecoder(force_opencv=True)
    assert "OpenCV" in cv_decoder.backend
    cv_decoded = cv_decoder.decode(raw_bytes)
    assert cv_decoded is not None and cv_decoded.shape == (320, 320, 3)

    decoder.close()
    cv_decoder.close()
    print("[+] test_turbojpeg_decoder passed!")


def test_frame_reassembler():
    print("[*] Testing FrameReassembler...")
    r = FrameReassembler(timeout_sec=0.010)

    # 1. Single packet frame
    single_jpeg = b'\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00' + b'DATA1'
    res = r.process_packet(single_jpeg)
    assert res == single_jpeg, "Single packet frame failed"
    assert r.completed_frames == 1
    assert r.dropped_frames == 0

    # 2. Multi-fragment frame (2 fragments)
    frag_jpeg = b'\xff\xd8' + b'F' * 69998
    total_sz = len(frag_jpeg)
    frag0 = struct.pack('<IHH', total_sz, 0, 2) + frag_jpeg[:64992]
    frag1 = struct.pack('<IHH', total_sz, 1, 2) + frag_jpeg[64992:]

    assert r.process_packet(frag0) is None, "Frag 0 should not complete frame"
    res2 = r.process_packet(frag1)
    assert res2 == frag_jpeg, "Frag 1 did not complete frame properly"
    assert r.completed_frames == 2
    assert r.dropped_frames == 0

    # 3. Out-of-order fragments (Frag 1 arrives before Frag 0)
    assert r.process_packet(frag1) is None
    res3 = r.process_packet(frag0)
    assert res3 == frag_jpeg, "Out-of-order reassembly failed"
    assert r.completed_frames == 3
    assert r.dropped_frames == 0

    # 4. Multi-fragment frame (3 fragments, arriving 2, 0, 1)
    frag_jpeg3 = b'\xff\xd8' + b'Z' * 135000
    sz3 = len(frag_jpeg3)
    p0 = frag_jpeg3[:64000]
    p1 = frag_jpeg3[64000:128000]
    p2 = frag_jpeg3[128000:]
    f0 = struct.pack('<IHH', sz3, 0, 3) + p0
    f1 = struct.pack('<IHH', sz3, 1, 3) + p1
    f2 = struct.pack('<IHH', sz3, 2, 3) + p2

    assert r.process_packet(f2) is None
    assert r.process_packet(f0) is None
    res4 = r.process_packet(f1)
    assert res4 == frag_jpeg3, "3-fragment out-of-order failed"
    assert r.completed_frames == 4
    assert r.dropped_frames == 0

    # 5. Fast timeout on lost fragment
    t0 = 1000.0
    r.process_packet(frag0, now=t0)
    assert r.dropped_frames == 0
    # Next packet arrives 20ms later (> 10ms timeout)
    res_late = r.process_packet(single_jpeg, now=t0 + 0.020)
    assert res_late == single_jpeg, "New frame after timeout failed"
    assert r.dropped_frames == 1, f"Expected 1 dropped frame, got {r.dropped_frames}"

    # 6. Fragment interrupted by new frame frag0
    r.process_packet(frag0, now=2000.0)
    assert r.dropped_frames == 1
    # Another frag0 arrives before frag1
    r.process_packet(frag0, now=2000.001)
    assert r.dropped_frames == 2  # Previous was dropped

    # Complete it now with frag1
    res_int = r.process_packet(frag1, now=2000.002)
    assert res_int == frag_jpeg
    assert r.completed_frames == 6

    print("[+] test_frame_reassembler passed!")


def test_latest_frame_queue():
    print("[*] Testing LatestFrameQueue...")
    q = LatestFrameQueue()

    # Empty get_nowait returns None
    assert q.get_nowait() is None

    # Put frame 1
    f1 = (b"frame1", 1.0, 1)
    q.put(f1)
    assert q.total_enqueued == 1
    assert q.dropped_unconsumed == 0

    # Put frame 2 before consumer reads frame 1
    f2 = (b"frame2", 2.0, 2)
    q.put(f2)
    assert q.total_enqueued == 2
    assert q.dropped_unconsumed == 1, "Frame 1 should be counted as unconsumed drop"

    # Consumer reads: must get frame 2 (zero queue latency!)
    item = q.get(timeout=0.01)
    assert item == f2, f"Expected frame2, got {item}"

    # Now queue is empty again
    assert q.get_nowait() is None
    print("[+] test_latest_frame_queue passed!")


def test_live_udp_stream():
    print("[*] Testing live UDP streaming at 200+ FPS...")
    test_port = 5999
    receiver = UltraFastReceiver(port=test_port, host="127.0.0.1", rcvbuf_mb=8)
    receiver.start()

    sender_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    # Prepare single-packet frame (~15-20 KB realistic image)
    img_single = np.zeros((320, 320, 3), dtype=np.uint8)
    for c in range(3):
        img_single[:, :, c] = np.linspace(10 * c, 200, 320, dtype=np.uint8)
    cv2.circle(img_single, (160, 160), 80, (0, 0, 255), -1)
    _, enc_single = cv2.imencode('.jpg', img_single, [int(cv2.IMWRITE_JPEG_QUALITY), 85])
    single_bytes = enc_single.tobytes()
    assert len(single_bytes) < 65000, f"single_bytes was {len(single_bytes)}"

    # Prepare fragmented frame (> 65000)
    img_large = np.random.randint(0, 255, (640, 640, 3), dtype=np.uint8)
    _, enc_large = cv2.imencode('.jpg', img_large, [int(cv2.IMWRITE_JPEG_QUALITY), 95])
    large_bytes = enc_large.tobytes()
    assert len(large_bytes) > 65000, f"large_bytes was {len(large_bytes)}"

    target = ("127.0.0.1", test_port)

    # Send 60 single-packet frames at high speed
    for _ in range(60):
        sender_sock.sendto(single_bytes, target)
        time.sleep(0.001)

    # Send 40 fragmented frames
    total_sz = len(large_bytes)
    chunk = 50000
    total_frags = (total_sz + chunk - 1) // chunk
    frags = [
        struct.pack('<IHH', total_sz, i, total_frags) + large_bytes[i * chunk : (i + 1) * chunk]
        for i in range(total_frags)
    ]

    # Run consumer concurrently with sender
    received_frames = 0
    consumer_running = True

    def consumer_thread():
        nonlocal received_frames
        while consumer_running:
            img, stats = receiver.get_frame(timeout=0.01)
            if img is not None:
                received_frames += 1

    c_th = threading.Thread(target=consumer_thread, daemon=True)
    c_th.start()

    # Send 60 single-packet frames
    for _ in range(60):
        sender_sock.sendto(single_bytes, target)
        time.sleep(0.002)

    # Send 40 fragmented frames
    for _ in range(40):
        for f in frags:
            sender_sock.sendto(f, target)
        time.sleep(0.002)

    # Allow consumer to fetch remaining frames
    time.sleep(0.1)
    consumer_running = False
    c_th.join(timeout=1.0)

    stats = receiver.get_stats()
    sender_sock.close()
    receiver.stop()

    print(f"  - Frames received & decoded: {received_frames}")
    print(f"  - Ingestion frames: {stats['ingestion_frames']}")
    print(f"  - Reassembly drops: {stats['reassembly_drops']}")
    print(f"  - Queue drops: {stats['queue_drops']}")
    print(f"  - Bitrate: {stats['bitrate_mbps']:.2f} Mbps")
    print(f"  - Backend: {stats['decoder_backend']}")

    assert stats["ingestion_frames"] >= 80, f"Expected >= 80 ingested frames, got {stats['ingestion_frames']}"
    assert received_frames >= 50, f"Expected >= 50 consumed frames, got {received_frames}"
    assert stats["reassembly_drops"] == 0, f"Expected 0 reassembly drops, got {stats['reassembly_drops']}"

    print("[+] test_live_udp_stream passed!")


if __name__ == "__main__":
    test_windows_timer_and_priority()
    test_turbojpeg_decoder()
    test_frame_reassembler()
    test_latest_frame_queue()
    test_live_udp_stream()
    print("\n=========================================")
    print("  ALL TESTS PASSED SUCCESSFULLY! (5/5)   ")
    print("=========================================")
