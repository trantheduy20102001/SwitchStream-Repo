const { addonBuilder, serveHTTP } = require('stremio-addon-sdk');
const axios = require('axios');

const NGUONC_API = "https://phim.nguonc.com/api";
const HEADERS = { 
    "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64)",
    "Referer": "https://phim.nguonc.com/" 
};

const builder = new addonBuilder({
    id: 'org.nguonc.stremio',
    version: '1.0.1', // Tăng version lên
    name: 'NguonC Provider',
    description: 'Xem phim trực tiếp từ API NguonC',
    resources: ['stream'],
    types: ['movie', 'series'],
    idPrefixes: ['nguonc:'], 
    catalogs: []
});

builder.defineStreamHandler(async (args) => {
    // Lấy slug phim từ ID (VD: nguonc:hoa-thien-cot -> hoa-thien-cot)
    const slug = args.id.replace('nguonc:', '');
    console.log(`[NguonC] Đang lấy stream cho slug: ${slug}`);

    try {
        const response = await axios.get(`${NGUONC_API}/film/${slug}`, { headers: HEADERS });
        const movie = response.data.movie;
        
        let streams = [];

        // API NguonC chia tập theo Server, ví dụ: movie.episodes[0].items[0].m3u8
        if (movie && movie.episodes && movie.episodes.length > 0) {
            // Lặp qua tất cả các server (Vietsub, Thuyết minh...)
            movie.episodes.forEach(server => {
                if (server.items && server.items.length > 0) {
                    server.items.forEach(ep => {
                        // SwitchStream cần link m3u8 trực tiếp để phát
                        if (ep.m3u8) {
                            streams.push({
                                title: `${server.server_name} - ${ep.name}`,
                                url: ep.m3u8
                            });
                        }
                    });
                }
            });
        }

        // Giới hạn chỉ trả về 10 link đầu tiên để app không bị lag nếu phim quá nhiều tập
        if (streams.length > 10) {
            streams = streams.slice(0, 10);
        }

        console.log(`[NguonC] Tìm thấy ${streams.length} link stream.`);
        return { streams };

    } catch (error) {
        console.error(`[NguonC] Lỗi khi lấy stream:`, error.message);
        return { streams: [] };
    }
});

serveHTTP(builder.getInterface(), { port: 10000 }); // Render sẽ tự gán port
console.log('✅ Addon NguonC đang chạy!');
