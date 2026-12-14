import { makeGrabber } from "../test-utils";
import { source } from "./model";

// Payloads below are trimmed copies of what i.sankakuapi.com answers.
describe("Sankaku", () => {
    beforeAll(makeGrabber);

    describe("JSON API (keyset on idol, posts on chan)", () => {
        const api = source.apis.json;
        const url = (query: any, baseUrl: string, previous?: any) => api.search.url(query, { page: query.page, limit: 40, loggedIn: false, baseUrl }, previous) as any;
        const parse = (src: string, url: string = "https://i.sankakuapi.com/v2/posts/keyset?lang=en&limit=40&tags=1girl") => api.search.parse(src, 200, url) as any;

        it("builds the idol keyset URL", () => {
            const res = url({ search: "1girl", page: 1 }, "https://idol.sankakucomplex.com");
            expect(res.url).toEqual("https://i.sankakuapi.com/v2/posts/keyset?lang=en&limit=40&tags=1girl");
        });

        it("still builds the chan posts URL and refuses idol page jumps without previous information", () => {
            expect(url({ search: "1girl", page: 1 }, "https://chan.sankakucomplex.com").url)
                .toEqual("https://capi-v2.sankakucomplex.com/posts?lang=en&page=1&limit=40&tags=1girl");
            expect(url({ search: "1girl", page: 2 }, "https://idol.sankakucomplex.com").error).toBeDefined();
        });

        it("still reads a bare posts array", () => {
            const res = parse(JSON.stringify([{
                id: 123, md5: "a230b9adc2e1a6880507f65ed9b8c192",
                file_url: "https://cs.sankakucomplex.com/data/a2/30/a230b9adc2e1a6880507f65ed9b8c192.jpg",
                preview_url: "https://cs.sankakucomplex.com/data/preview/a2/30/a230b9adc2e1a6880507f65ed9b8c192.jpg",
                width: 1280, height: 858,
                created_at: { s: 1794326514 },
                total_score: 9,
                author: { name: "just_juan" },
                tags: [{ name: "1girl", type: 0 }],
            }]));
            expect(res.images.length).toEqual(1);
            expect(res.images[0].md5).toEqual("a230b9adc2e1a6880507f65ed9b8c192");
        });

        it("reads posts, drops signup-walled ones, and gives the next-page URL", () => {
            const res = parse(JSON.stringify({
                meta: { next: "eb5b9deccaafd71f05d53704d5419997", prev: null, page_count: 0 },
                data: [
                    {
                        id: "elR0q5y2MgK", rating: "e", md5: "a230b9adc2e1a6880507f65ed9b8c192",
                        file_url: "https://iv.sankakucomplex.com/data/a2/30/a230b9adc2e1a6880507f65ed9b8c192.jpg?token=x",
                        preview_url: "https://iv.sankakucomplex.com/data/preview/a2/30/a230b9adc2e1a6880507f65ed9b8c192.avif?token=y",
                        sample_url: "https://iv.sankakucomplex.com/data/a2/30/a230b9adc2e1a6880507f65ed9b8c192.jpg?token=x",
                        width: 1280, height: 858, file_ext: "jpg", file_type: "image/jpeg",
                        created_at: { json_class: "Time", s: 1794326514, n: 0 },
                        total_score: 9,
                        author: { id: "3WKaoyYYRJ0", name: "just_juan" },
                        tags: [{ name: "1girl", type: 0 }],
                    },
                    {
                        id: "9PMw9mBbrBK", rating: "e", md5: "ca681c69c6389add394ab36bfb7a4052",
                        file_url: null, preview_url: null, sample_url: null,
                        width: 728, height: 708, file_ext: "mp4", file_type: "video/mp4",
                        created_at: { json_class: "Time", s: 1796400519, n: 0 },
                        total_score: 0,
                        author: { id: "x", name: "Hoff" },
                        tags: [],
                        redirect_to_signup: true,
                    },
                ],
            }));
            expect(res.error).toBeUndefined();
            expect(res.images.length).toEqual(1);
            expect(res.images[0].md5).toEqual("a230b9adc2e1a6880507f65ed9b8c192");
            expect(res.images[0].author).toEqual("just_juan");
            expect(res.urlNextPage).toEqual("https://i.sankakuapi.com/v2/posts/keyset?lang=en&limit=40&tags=1girl&next=eb5b9deccaafd71f05d53704d5419997");
            expect(res.urlPrevPage).toBeUndefined();
        });

        it("treats an empty result page as an empty page without a next URL", () => {
            const res = parse(JSON.stringify({ meta: { next: null, prev: null, page_count: 0 }, data: [] }));
            expect(res.error).toBeUndefined();
            expect(res.images).toEqual([]);
            expect(res.urlNextPage).toBeUndefined();
        });

        it("reports a body that is not JSON instead of throwing", () => {
            expect(parse("<html>login</html>").error).toBeDefined();
        });
    });
});
