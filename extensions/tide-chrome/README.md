# Tide RSS Clipper (Chrome Extension)

Extension Manifest V3 tự động quét RSS / Atom / JSON Feed / YouTube / Reddit / GitHub trên trang web bạn đang xem và thêm thẳng vào Tide — **kể cả khi ứng dụng desktop chưa mở** (hỗ trợ cả **macOS** và **Linux**).

- **Extension ID cố định:** `eojdfdhnlipeejekipgciaedpfciafam`
- **Native Messaging Host:** `app.tide.reader`

## Cách cài đặt

1. Cài đặt Native Messaging Helper (chỉ cần chạy 1 lần):
   ```sh
   scripts/install_chrome_host.sh
   ```
   *(Hoặc trong app Tide: **Tools → Chrome Extension... → Set up for Chrome**.)*

2. Mở Chrome và truy cập `chrome://extensions/`.
3. Bật **Developer mode** (góc trên bên phải).
4. Bấm **Load unpacked** (hoặc kéo-thả thư mục) và chọn:
   - `extensions/tide-chrome` trong repo này, hoặc
   - macOS: `Tide.app/Contents/Resources/chrome-extension`
   - Linux: `~/.local/share/tide/chrome-extension` (hoặc `/usr/share/tide/chrome-extension`)
5. Ghim icon **Tide** lên thanh công cụ Chrome.

## Cách hoạt động

- Khi bạn duyệt web, `content.js` tự động tìm:
  - Thẻ `<link rel="alternate">` chuẩn RSS / Atom / JSON Feed
  - Trang XML/Atom feed mở trực tiếp
  - Kênh & playlist YouTube, subreddit Reddit, releases & commits của repo GitHub
  - Các đường dẫn feed phổ biến trên cùng domain
- Số lượng feed phát hiện được hiện ngay trên badge của icon Tide.
- **Nếu Tide đang mở:** extension gửi RPC qua IPC socket (`QLocalServer`) -> sidebar cập nhật ngay lập tức và app tải bài viết mới ngay.
- **Nếu Tide đang đóng:** extension gọi `Tide --native-host` (headless, không bật cửa sổ, không giữ khoá DB sau khi trả lời) -> lưu thẳng vào `tide.db`, lần mở app tiếp theo sẽ tự tải bài mới.
- **Nếu chưa cài helper:** popup vẫn hỗ trợ fallback qua đường dẫn `tide://subscribe?url=...`.

## Gỡ cài đặt helper

```sh
scripts/install_chrome_host.sh --uninstall
```
