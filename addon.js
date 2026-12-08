const { addonBuilder, serveHTTP } = require('stremio-addon-sdk');
const axios = require('axios');

const NGUONC_API = "https://phim.nguonc.com/api";
const HEADERS = { 
    "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64)",
    "Referer": "https://phim.nguonc.com/" 
};

const builder = new addonBuilder({
    id: 'org.nguonc.stremio',
    version: '1.0.2', // Tăng version
    name: 'NguonC Provider',
    description: 'Xem phim trực tiếp từ API NguonC',
    resources: ['stream'],
    types: ['movie', 'series'],
    idPrefixes: ['nguonc:'], 
    catalogs: []
});

builder.defineStreamHandler(async (args) => {
    const slug = args.id.replace('nguonc:', '');
    console.log(`[NguonC] Đang lấy stream cho slug: ${slug}`);

    try {
        const response = await axios.get(`${NGUONC_API}/film/${slug}`, { headers: HEADERS });
        const movie = response.data.movie;
        
        let streams = [];

        if (movie && movie.episodes && movie.episodes.length > 0) {
            // Lấy server đầu tiên (thường là Vietsub #1)
            const firstServer = movie.episodes[0];
            if (firstServer.items && firstServer.items.length > 0) {
                // Giới hạn chỉ xử lý 3 tập đầu tiên để tránh quá tải
                const episodesToProcess = firstServer.items.slice(0, 3);
                
                for (const ep of episodesToProcess) {
                    if (ep.embed) {
                        // Gọi vào trang embed để tìm link m3u8 ẩn bên trong
                        const m3u8Url = await extractM3u8FromEmbed(ep.embed);
                        if (m3u8Url) {
                            streams.push({
                                title: `${firstServer.server_name} - Tập ${ep.name}`,
                                url: m3u8Url
                            });
                        }
                    }
                }
            }
        }

        console.log(`[NguonC] Tìm thấy ${streams.length} link stream.`);
        return { streams };

    } catch (error) {
        console.error(`[NguonC] Lỗi khi lấy stream:`, error.message);
        return { streams: [] };
    }
});

// Hàm phụ để mở iframe và trích xuất link m3u8
async function extractM3u8FromEmbed(embedUrl) {
    try {
        const res = await axios.get(embedUrl, { 
            headers: { 
                ...HEADERS, 
                "Referer": "https://phim.nguonc.com/",
                "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36"
            } 
        });
        
        const html = res.data;
        
        // Tìm link m3u8 bằng regex
        const m3u8Regex = /(https?:\/\/[^"'\s]+\.m3u8[^"'\s]*)/;
        const match = html.match(m3u8Regex);
        
        if (match) {
            return match[1];
        }
        
        // Nếu không tìm thấy, thử tìm trong các thuộc tính data-* hoặc script
        const dataRegex = /(https?:\/\/[^"'\s]+\.m3u8[^"'\s]*)/g;
        const allMatches = html.match(dataRegex);
        if (allMatches && allMatches.length > 0) {
            return allMatches[0];
        }

        return null;
    } catch (error) {
        console.error(`[Extract] Lỗi khi mở embed ${embedUrl}:`, error.message);
        return null;
    }
}

serveHTTP(builder.getInterface(), { port: 10000 });
console.log('✅ Addon NguonC đang chạy!');
