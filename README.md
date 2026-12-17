# SwitchStream (homebrew Nintendo Switch)

Ứng dụng xem phim online cho Switch, giao diện theo ảnh mẫu bạn cung cấp
(nền tím-đen, lưới phim hot, panel "Quản lý Repository"), chức năng theo
mô hình CloudStream: nhiều "repository" nguồn phim, xem danh sách, tìm
kiếm, xem chi tiết + chọn tập, phát qua Web Applet hệ thống.

Nguồn mặc định: **NguonC** (`https://phim.nguonc.com/api`). Bạn có thể
thêm các nguồn khác cùng cấu trúc API (`/films/phim-moi-cap-nhat`,
`/films/danh-sach/{slug}`, `/films/search`, `/film/{slug}`) ngay trong
app, qua panel Repository (phím **Y**).

### Thêm Repository bằng link cài đặt (giống CloudStream)

Trong panel Repository, chọn "**+ Dán link cài đặt Repository**" rồi
nhập 1 URL trỏ tới file JSON manifest (không phải URL của trang web
phim), dạng:

```json
{
  "name": "NguonC",
  "base_url": "https://phim.nguonc.com/api"
}
```

App tự tải file này về, đọc `name`/`base_url` rồi thêm vào danh sách —
y hệt cách CloudStream cài 1 repository từ link. File mẫu có sẵn ở
`assets/sample-repo-manifest.json`, bạn có thể host file này (hoặc file
tương tự cho nguồn phim khác tương thích cùng cấu trúc API) lên GitHub
Raw / GitHub Pages / Apps Script rồi chia sẻ link đó cho người khác cài
vào app, giống cách bạn đang làm với `games.json` của
SWITCH-VIET-HOA-STORE.

## ⚠️ Quan trọng — đọc trước khi build

Code này được viết trong môi trường **không có devkitPro, không có
mạng, không build/chạy thử được binary ARM64**. Toàn bộ kiến trúc, API
gọi tới libnx/SDL2/curl/Jansson là đúng theo tài liệu công khai mình biết,
nhưng **chưa được compile hay test trên máy thật**. Nhiều khả năng bạn
sẽ gặp vài lỗi biên dịch nhỏ (tên hàm/field lệch theo đúng phiên bản SDK
bạn đang cài) — gửi lại log lỗi cho mình, mình sẽ sửa tiếp.

Phần rủi ro nhất: `source/player.c` — mở video qua Web Applet hệ thống
(`webPageCreate`/`webConfigShow`), đặc biệt đoạn tự host local HTTP
server cho link `.m3u8` không có `embed`. Đây là kỹ thuật phổ biến
trong cộng đồng homebrew nhưng **cần bạn test thực tế trên Switch**.
Nếu phim có sẵn field `embed` (link trang xem có player riêng), đường
đó chắc chắn hơn nhiều so với phát `.m3u8` trực tiếp.

## Cài gói cần thiết (devkitPro MSYS2)

```
dkp-pacman -S switch-dev switch-sdl2 switch-sdl2_image switch-sdl2_ttf \
    switch-curl switch-mbedtls switch-jansson switch-libmpv \
    switch-zlib switch-bzip2 switch-libjpeg-turbo switch-libpng \
    switch-freetype switch-libwebp
```

## Việc cần làm trước khi build lần đầu

1. **Thêm font**: bỏ 1 file `.ttf` có dấu tiếng Việt vào
   `romfs/fonts/app.ttf` (xem `romfs/fonts/DOC_DAT_FONT_VAO_DAY.txt`).
2. Icon `assets/icon.jpg` (256x256) mình đã tạo sẵn từ icon bạn gửi.
3. `export DEVKITPRO=/path/to/devkitpro` (nếu MSYS2 chưa tự set).

## Build

```
make clean
make
```

Ra file `SwitchStream.nro` — copy vào thẻ nhớ Switch
(`/switch/SwitchStream/SwitchStream.nro`) rồi chạy qua Homebrew
Launcher/Album như bình thường.

## Tính năng

- **Trang chủ** giống ảnh mẫu: sidebar menu, ô tìm kiếm, nút Repository,
  WiFi + đồng hồ, banner phim nổi bật (tự chuyển, có chấm trang), các hàng
  phim ngang: Phim hot hôm nay, Phim bộ mới, Phim lẻ mới, Hoạt hình, TV Shows
  (cuối mỗi hàng có ô "Xem thêm").
- **Danh mục** Phim bộ / Phim lẻ / TV Shows / Hoạt hình: lưới 6 cột, tự tải
  trang tiếp khi cuộn xuống.
- **Khám phá**: lọc theo thể loại, quốc gia, năm phát hành.
- **Tìm kiếm** bằng bàn phím hệ thống.
- **Chi tiết phim**: poster, chất lượng, ngôn ngữ, năm, thời lượng, thể
  loại, quốc gia, diễn viên, mô tả; chọn server + tập; nút **Xem tiếp** nhớ
  tập đang xem; **Yêu thích**.
- **Yêu thích** và **Lịch sử xem** (lưu trên thẻ nhớ, X để xoá từng phim).
- **Quản lý Repository** kiểu CloudStream: thêm bằng link cài đặt hoặc link
  rút gọn, 1 repo chứa nhiều nguồn, chọn nguồn đang dùng, xoá, Làm mới.
- **Cài đặt**: quản lý repo, kiểm tra/cài bản cập nhật, xoá lịch sử/yêu
  thích (bấm A 2 lần để xác nhận), giới thiệu.
- Ảnh và dữ liệu tải ở luồng nền nên giao diện không bị đứng; hình bo góc,
  viền, hình tròn đều được khử răng cưa.

## Điều khiển

| Nút | Chức năng |
| --- | --- |
| D-pad / cần analog trái hoặc phải | Di chuyển (giữ để cuộn liên tục, gạt mạnh cuộn nhanh hơn) |
| A | Chọn / mở / phát |
| B | Quay lại |
| X | Tìm kiếm (ở Yêu thích/Lịch sử: xoá phim) |
| Y | Mở Quản lý Repository (ở trang phim: Yêu thích) |
| L / R | Đổi server ở trang phim |
| - | Cập nhật app (khi có bản mới) |
| + | Thoát |

Dùng được Joy-Con gắn máy, Joy-Con rời, Pro Controller, kể cả cắm thêm
khi app đang chạy.

## Định dạng link Repository

```json
{ "name": "NguonC", "base_url": "https://phim.nguonc.com/api" }
```
hoặc 1 repo nhiều nguồn:
```json
{ "name": "Kho phim của tôi",
  "sources": [ { "name": "NguonC", "base_url": "https://phim.nguonc.com/api" },
               { "name": "Nguồn khác", "base_url": "https://.../api" } ] }
```
Mỗi nguồn phải có API cùng kiểu NguonC (`/films/phim-moi-cap-nhat`,
`/films/danh-sach/...`, `/films/the-loai/...`, `/films/search`, `/film/{slug}`).

## Cấu trúc code

```
source/
  main.c       - các màn hình, điều hướng, xử lý nút
  ui.c/.h      - vẽ (khử răng cưa), cache chữ, icon, gradient
  input.c/.h   - nút + cần analog, lặp khi giữ, hotplug tay cầm
  imgcache.c/.h- tải + giải mã + thu nhỏ ảnh ở luồng nền
  jobs.c/.h    - gọi API ở luồng nền
  api_nguonc.c/.h - gọi & parse API kiểu NguonC (Jansson)
  repo.c/.h    - repository/nguồn (repos.json)
  store.c/.h   - yêu thích, lịch sử (favorites.json, history.json)
  player.c/.h  - phát video qua trình duyệt hệ thống
  update.c/.h, version.h - tự cập nhật qua GitHub Releases
  net.c/.h     - HTTP (libcurl)
romfs/
  fonts/app.ttf - font tiếng Việt (bạn tự thêm)
  icons/*.png   - icon giao diện
  logo.png      - logo nhỏ ở sidebar
```

## Tự cập nhật app qua GitHub Releases

`source/version.h` khai báo `APP_VERSION` hiện tại và `UPDATE_REPO`
(repo GitHub chứa Release). Lúc mở app, SwitchStream gọi
`GET https://api.github.com/repos/{UPDATE_REPO}/releases/latest`, so
sánh `tag_name` với `APP_VERSION`, và tìm asset đính kèm có đuôi
`.nro`. Nếu bản trên GitHub mới hơn, banner xuất hiện góc trên bên
phải trang chủ, nhấn **-** để tải về và ghi đè đúng file
`sdmc:/switch/SwitchStream/SwitchStream.nro`.

Cách phát hành bản mới (giống quy trình bạn đang dùng cho
switch-viet-hoa-data):
1. Build bản mới, đổi `APP_VERSION` trong `source/version.h` **và**
   `APP_VERSION` trong `Makefile` cho khớp (vd `1.1.0`).
2. Tạo Release mới trên GitHub repo bạn khai trong `UPDATE_REPO`
   (`trantheduy20102001/SwitchStream-Repo`), gắn tag đúng bằng số
   version (vd `v1.1.0` hoặc `1.1.0` đều được, app tự bỏ chữ `v`).
3. Đính kèm file `SwitchStream.nro` vừa build làm asset của Release đó.

App **không tự khởi động lại** sau khi cập nhật (để tránh dùng API
relaunch libnx chưa kiểm chứng kỹ) — sau khi tải xong, app sẽ thoát và
bạn mở lại thủ công.

## Giới hạn hiện tại (cần bạn test trên máy thật)

- Phát phim qua trình duyệt hệ thống (Web Applet): ưu tiên link `embed`,
  nếu không có thì phát `.m3u8`. Phần này chưa thử được trên Switch thật.
- Đường dẫn thể loại/quốc gia ở mục Khám phá đoán theo menu NguonC; mục
  nào báo "Không có phim nào" thì báo lại để sửa slug.
- NguonC không có danh mục "Anime" riêng nên dùng "Hoạt hình".
- Chưa hỗ trợ cảm ứng.
