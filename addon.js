const { addonBuilder, serveHTTP } = require('stremio-addon-sdk');
const axios = require('axios');
const cloudscraper = require('cloudscraper');

const NGUONC_API = "https://phim.nguonc.com/api";
const HEADERS = { 
    "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36",
    "Referer": "https://phim.nguonc.com/"
};

const builder = new addonBuilder({
    id: 'org.nguonc.stremio',
    version: '1.0.4',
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
                // Chỉ test tập đầu tiên để tránh quá tải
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
                        console.log(`[KẾT QUẢ] Không tìm thấy link m3u8.`);
                    }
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
        console.log(`[Cloudscraper] Đang tải: ${embedUrl}`);
        
        // Dùng cloudscraper để vượt Cloudflare
        const html = await cloudscraper.get(embedUrl, {
            headers: {
                ...HEADERS,
                "Referer": "https://phim.nguonc.com/"
            },
            timeout: 15000
        });

        console.log(`[Đã tải embed] Độ dài HTML: ${html.length} ký tự`);

        // Tìm link m3u8 bằng nhiều mẫu regex
        const patterns = [
            /(https?:\/\/[^"'\s]+\.m3u8[^"'\s]*)/,
            /file\s*:\s*["']([^"']+\.m3u8[^"']*)["']/,
            /source\s*:\s*["']([^"']+\.m3u8[^"']*)["']/
        ];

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
        console.error(`[LỖI CLOUDSCRAPER] Không thể tải ${embedUrl}: ${error.message}`);
        return null;
    }
}

// Render sẽ tự động cấp PORT, nếu chạy local thì dùng 10000
const port = process.env.PORT || 10000;
serveHTTP(builder.getInterface(), { port: port });
console.log(`✅ Addon NguonC đang chạy trên port ${port}!`);
