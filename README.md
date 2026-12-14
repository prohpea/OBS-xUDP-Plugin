# OBS xUDP Plugin (v3.0)

Plugin lọc màu GPU (HLSL) & truyền luồng JPEG qua UDP độ trễ thấp cho **OBS Studio (PC1, 64-bit)** sang **MousebotCppv1.5.1 / Receiver (PC2)** ở tốc độ **144–240 FPS** (không gây nghẽn render thread của OBS).

## Thông số hợp đồng PC1 <-> PC2

| Thành phần | Giá trị chuẩn |
| --- | --- |
| Target FPS | 144 FPS (6.94 ms) hoặc 240 FPS (4.17 ms) |
| Resolution | 320 x 320 (tỷ lệ 1:1) |
| UDP Port | 5000 |
| Reassembly Timeout | 5.0 ms (khởi tạo 5 ms; receiver tự thích ứng 10–65 ms) |
| Wire Framing | `<= 65,000 B`: raw JPEG 1 datagram; `> 65,000 B`: header `<IHH` + payload `>= 1464 B` |
| JPEG Quality | 75 - 85 (mặc định `80`) |

---

## 1. Cài đặt trên PC1 (OBS Studio)

### Cách 1 (Khuyến nghị — 1-click)
1. Nếu tải ZIP từ GitHub, hãy **Extract All (Giải nén)** ra thư mục riêng (không chạy trực tiếp bên trong cửa sổ xem trước ZIP).
2. Nhấp đúp `install.bat` (script tự gỡ chặn Mark-of-the-Web và tự xin quyền Administrator khi cài vào `Program Files`).

### Cách 2 (PowerShell / CLI)
Mở PowerShell (hoặc Command Prompt), `cd` vào đúng thư mục chứa `install.ps1`, rồi chạy:

```powershell
cd "<duong-dan-thu-muc-chua-install>\OBS-xUDP-Plugin-main"
powershell -NoProfile -ExecutionPolicy Bypass -File .\install.ps1
```

Các tùy chọn hỗ trợ:
- Chỉ định thư mục OBS tùy chỉnh / Portable / Steam: `.\install.ps1 -ObsDir "D:\OBS-Portable"` (hỗ trợ cả đường dẫn có khoảng trắng và `&` qua `install.bat -ObsDir "C:\OBS & Test" -NoPause`)
- Gỡ cài đặt hoàn toàn (`obs-color-correction.dll` được xóa sạch ngay cả khi không có `*.orig.bak`, và `turbojpeg.dll` của OBS được giữ nguyên nếu không có backup): `.\install.ps1 -Uninstall` (hoặc `install.bat -Uninstall`)

> **Lưu ý OBS Safe Mode:** Nếu OBS đang mở và bị đóng cưỡng bức trong lúc cài đặt, OBS Studio 32/33+ có thể hiện hộp thoại **Safe Mode** ở lần mở kế tiếp. Hãy chọn **Normal Launch** để các plugin bên thứ ba (gồm `OBS xUDP`) vẫn được nạp.

---

## 2. Cấu hình OBS Studio (PC1)

### Video Output (Bắt buộc để không bị kẹt 60 FPS)
Vào **File -> Settings -> Video**:
- **FPS Type:** `Integer FPS Value` (hoặc `Fractional FPS Value`)
- **FPS Value:** `144` hoặc `240`
- *(Lưu ý: Filter chạy theo vòng lặp render của OBS; nếu Video FPS là 30 hoặc 60 thì `Max Network FPS` dù đặt 144/240 vẫn bị giới hạn ở 30/60 FPS).*

### Bộ lọc trên Game Capture
Chuột phải nguồn **Game Capture -> Filters -> Effect Filters (+) -> `OBS xUDP`**:
*(Plugin vẫn giữ ID nội bộ `color_correction_filter` để tương thích 100% các scene đã lưu từ v2.x, nhưng đổi tên hiển thị sang `OBS xUDP` để không trùng với `Color Correction` mặc định của OBS.)*

- **Network Output (`udp_enabled`):** Bật (khi tắt, plugin bỏ qua toàn bộ xử lý GPU/CPU)
- **Output Resolution (`output_resolution`):** `320x320 (1:1) - Tiny Fast Square`
- **Target IP (`udp_target_ip`):** IP LAN của PC2 (xem bằng `ipconfig` trên PC2)
- **Target Port (`udp_target_port`):** `5000`
- **JPEG Quality (`udp_jpeg_quality`):** `75` - `85` (mặc định `80`)
- **Chroma Subsampling (`udp_chroma_subsampling`):** `4:2:2 (Sharp Outlines)` (mặc định) hoặc `4:2:0 (Smaller / Faster)`
- **Max Network FPS (`udp_max_fps`):** `144` hoặc `240` (hỗ trợ `1..360`)
- **FOV (Crop Size) (`udp_fov`):** Vùng crop tâm màn hình trước khi resize (mặc định `800`; có thể chỉnh `320`–`800` tùy game), kết hợp **Zoom** / **Zoom Level** nếu cần
- **Color Enhancement (`enable_color_boost`):** Bật khi muốn khuếch đại viền trên GPU, kèm **Enhancement Strength** (`1.50 - 2.00`), **Reduce Background Colors** (bật), **Adaptive Enhancement** (tùy chọn)
- **Target Colors:** Bật **Enhance Purple Tones** (hoặc **Enhance Yellow Tones** / **Enhance Red Tones**)
- **Advanced:**
  - **Shadow Rejection (`shadow_reject`):** Mặc định **`0.0`** (vì `MousebotCppv1.5.1.exe` đã tự lọc `V >= 70` cho Purple và `V >= 100` cho Yellow; tăng nhẹ chỉ khi cần lọc nhiễu tối cho Red)
  - **Contrast Crush (Darken BG) (`contrast_crush`):** `0.65 - 1.00` (mặc định `1.0`)
  - **Enable Outline Thickening (Dilation) (`outline_dilate`):** Bật (`true`)

---

## 3. Tự biên dịch (Build) cục bộ trên PC1

Nếu muốn chỉnh sửa và build lại `obs-plugins\64bit\obs-color-correction.dll` trực tiếp trên PC1:

1. **Cài đặt môi trường build một lần** (tự tải CMake portable, header `libobs`, sinh `obs.lib` từ `obs.dll` cục bộ, và cài MSVC Build Tools nếu chưa có):
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\setup-build-env.ps1
   ```
2. **Build Release + chạy unit/loopback test + cập nhật DLL:**
   ```cmd
   build.bat
   ```
   *(Hỗ trợ `build.bat -Clean` hoặc `build.bat -NoPause`; chỉ ghi đè `obs-plugins\64bit\obs-color-correction.dll` khi `test_udp_protocol.exe` đạt 100%.)*

---

## 4. Bảng mã màu HSV chuẩn (`MousebotCppv1.5.1.exe` / OpenCV)

Hệ quy chiếu OpenCV (`H: 0-180`, `S: 0-255`, `V: 0-255`):

| Màu | Lower Bound `(H, S, V)` | Upper Bound `(H, S, V)` | Ghi chú |
| --- | --- | --- | --- |
| **Purple (Khuyên dùng)** | `(120, 95, 70)` | `(160, 255, 255)` | Khớp trực tiếp preset `purple` trong `MousebotCppv1.5.1.exe` |
| **Yellow** | `(20, 100, 100)` | `(30, 255, 255)` | Chuẩn lọc viền vàng |
| **Red (Dải thấp + cao)** | `(0, 100, 20)` / `(160, 100, 20)` | `(10, 255, 255)` / `(180, 255, 255)` | Kết hợp 2 dải qua `OR` |

---

## 5. Checklist nhanh bên PC2

- Mở cổng **UDP Inbound `5000`** trên Windows Defender Firewall (Network Profile: **Private**) ở PC2, và đảm bảo mạng LAN trên PC1/PC2 ở chế độ **Private**.
- Trên tool PC2 (`MousebotCppv1.5.1.exe`), chọn **UDP**, **Port: 5000**, đảm bảo `turbojpeg.dll` nằm cùng thư mục `.exe`, và chọn preset màu khớp với OBS PC1.
