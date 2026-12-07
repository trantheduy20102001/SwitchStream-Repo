
const { addonBuilder, serveHTTP } = require('stremio-addon-sdk');
const axios = require('axios');

// Cấu hình API chính thức của NguonC
const NGUONC_API = "https://phim.nguonc.com/api";
const HEADERS = { "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64)" };

// 1. Khai báo Manifest cho Stremio
const builder = new addonBuilder({
    id: 'org.nguonc.stremio',
    version: '1.0.0',
    name: 'NguonC Provider',
    description: 'Xem phim trực tiếp từ API NguonC',
    resources: ['stream'], // Addon chỉ cung cấp link stream
    types: ['movie', 'series'],
    idPrefixes: ['nguonc:'], // SwitchStream sẽ gọi addon này nếu ID có tiền tố này
    catalogs: []
});

// 2. Xử lý yêu cầu lấy link Stream
builder.defineStreamHandler(async (args) => {
    // args.id sẽ có dạng "nguonc:<slug_phim>" do SwitchStream truyền sang
    const slug = args.id.replace('nguonc:', '');
    console.log(`[NguonC] Đang lấy stream cho slug: ${slug}`);

    try {
        // Gọi API lấy chi tiết phim (bao gồm danh sách tập và link)
        const response = await axios.get(`${NGUONC_API}/film/${slug}`, { headers: HEADERS });
        const movie = response.data.movie;
        
        let streams = [];

        // Trích xuất link từ episodes
        if (movie && movie.episodes && movie.episodes.length > 0) {
            // Lấy tập đầu tiên (hoặc tập mới nhất) làm mặc định
            const firstEp = movie.episodes[0];
            
            // Ưu tiên link HLS (.m3u8) hoặc MP4
            if (firstEp.m3u8) {
                streams.push({
                    title: `Xem ${firstEp.name} (HLS)`,
                    url: firstEp.m3u8
                });
            }
            if (firstEp.embed) {
                streams.push({
                    title: `Xem ${firstEp.name} (Embed)`,
                    externalUrl: firstEp.embed // Dùng externalUrl nếu là link iframe
                });
            }
        }

        // Nếu API trả về link stream trực tiếp ở cấp phim
        if (streams.length === 0 && movie && movie.stream_url) {
            streams.push({
                title: `Xem phim (Trực tiếp)`,
                url: movie.stream_url
            });
        }

        return { streams };

    } catch (error) {
        console.error(`[NguonC] Lỗi khi lấy stream:`, error.message);
        // Trả về mảng rỗng nếu có lỗi để SwitchStream không bị treo
        return { streams: [] };
    }
});

// 3. Khởi động Server Addon
serveHTTP(builder.getInterface(), { port: 7000 });
console.log('✅ Addon NguonC đang chạy tại: http://127.0.0.1:7000/manifest.json');
