const { addonBuilder, serveHTTP } = require('stremio-addon-sdk');
const axios = require('axios');

const NGUONC_API = "https://phim.nguonc.com/api";
const HEADERS = { 
    "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36",
    "Referer": "https://phim.nguonc.com/",
    "Origin": "https://phim.nguonc.com"
};

const builder = new addonBuilder({
    id: 'org.nguonc.stremio',
    version: '1.0.3',
    name: 'NguonC Provider',
    description: 'Xem phim trực tiếp từ API NguonC',
    resources: ['stream'],
    types: ['movie', 'series'],
    idPrefixes: ['nguonc:'], 
    catalogs: []
});

builder.defineStreamHandler(async (args) => {
    const slug = args.id.replace('nguonc:', '');
    console.log(`\n--- [YÊU CẦU MỚI] Slug: ${slug} ---`);

    try {
        const response = await axios.get(`${NGUONC_API}/film/${slug}`, { headers: HEADERS });
        const movie = response.data.movie;
        
        let streams = [];

        if (movie && movie.episodes && movie.episodes.length > 0) {
            const firstServer = movie.episodes[0];
            if (firstServer.items && firstServer.items.length > 0) {
                const firstEp = firstServer.items[0];
                
                if (firstEp.embed) {
                    console.log(`[Embed URL] ${firstEp.embed}`);
                    const m3u8Url = await extractM3u8FromEmbed(firstEp.embed);
                    
                    if (m3u8Url) {
                        streams.push({
                            title: `${firstServer.server_name} - Tập ${firstEp.name}`,
                            url: m3u8Url
                        });
                    } else {
                        console.log(`[KẾT QUẢ] Không tìm thấy link m3u8 trong trang embed.`);
                    }
                } else {
                    console.log(`[LỖI] Tập phim không có trường 'embed'.`);
                }
            }
        }

        console.log(`[TỔNG KẾT] Trả về ${streams.length} link stream.`);
        return { streams };

    } catch (error) {
        console.error(`[LỖI API] ${error.message}`);
        return { streams: [] };
    }
});

    async function extractM3u8FromEmbed(embedUrl) {
    try {
        // Sử dụng proxy AllOrigins để vượt qua lỗi 403 (Cloudflare)
        const proxyUrl = `https://api.allorigins.win/raw?url=${encodeURIComponent(embedUrl)}`;
        
        console.log(`[Đang tải qua proxy] ${proxyUrl}`);
        
        const res = await axios.get(proxyUrl, { 
            timeout: 15000 // Tăng thời gian chờ lên 15 giây vì đi qua proxy sẽ chậm hơn
        });
        
        const html = res.data;
        console.log(`[Đã tải embed] Độ dài HTML: ${html.length} ký tự`);

        // Tìm link m3u8 bằng nhiều mẫu regex
        const patterns = [
            /(https?:\/\/[^"'\s]+\.m3u8[^"'\s]*)/,
            /file\s*:\s*["']([^"']+\.m3u8[^"']*)["']/,
            /source\s*:\s*["']([^"']+\.m3u8[^"']*)["']/
        ];
        
        // ... (các dòng code bên dưới giữ nguyên) ...

        for (const pattern of patterns) {
            const match = html.match(pattern);
            if (match && match[1]) {
                console.log(`[THÀNH CÔNG] Tìm thấy link m3u8: ${match[1]}`);
                return match[1];
            }
        }

        console.log(`[THẤT BẠI] Không khớp mẫu regex nào. 500 ký tự đầu của HTML:`);
        console.log(html.substring(0, 500));
        return null;

    } catch (error) {
        console.error(`[LỖI EMBED] Không thể tải ${embedUrl}: ${error.message}`);
        if (error.response) {
            console.error(`[LỖI EMBED] Status: ${error.response.status}`);
        }
        return null;
    }
}

serveHTTP(builder.getInterface(), { port: 10000 });
console.log('✅ Addon NguonC đang chạy!');
