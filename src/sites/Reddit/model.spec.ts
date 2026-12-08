import { makeGrabber, search } from "../test-utils";
import { source } from "./model";

describe("Reddit source", () => {
    beforeAll(makeGrabber);
    const api = source.apis.json;
    const post = {kind: "t3", data: {id: "abc123", title: "Forest", url: "https://i.redd.it/forest.png", post_hint: "image", subreddit: "EarthPorn"}};

    it("preserves keyword filters and uses listing endpoints for empty searches", () => {
        expect(search(api, "subreddit:EarthPorn sort:new")).toContain("/r/EarthPorn/new.json?");
        const url = String(search(api, "author:artist blue_sky rating:safe"));
        expect(url).toMatch(/^\/search.json\?/);
        expect(decodeURIComponent(url)).toContain("blue sky author:artist self:no");
        expect(url).not.toContain("rating");
        expect(search(api, "cat", 3)).toHaveProperty("error");
    });

    it("uses the returned cursor without dropping or duplicating the query", () => {
        const url = "https://www.reddit.com/search.json?q=forest&limit=10&after=t3_old";
        const result = api.search.parse(JSON.stringify({kind: "Listing", data: {children: [post], after: "t3_next"}}), 200, url) as IParsedSearch;
        expect(result.images).toHaveLength(1);
        expect(result.urlNextPage).toBe("https://www.reddit.com/search.json?q=forest&limit=10&after=t3_next");
        expect(result.imageCount).toBeUndefined(); // Returned media count is not a total.
        const last = api.search.parse(JSON.stringify({kind: "Listing", data: {children: [], after: null}}), 200, url) as IParsedSearch;
        expect(last.urlNextPage).toBeUndefined();
    });

    it("reports denied access and malformed listings and extracts crosspost media", () => {
        expect(api.search.parse("<html>Denied</html>", 403)).toHaveProperty("error");
        expect(api.search.parse('{"kind":"Listing","data":{}}', 200)).toHaveProperty("error");
        const child = {kind: "t3", data: {url: "https://www.reddit.com/r/demo/comments/id", crosspost_parent_list: [post.data]}};
        const result = api.search.parse(JSON.stringify({kind: "Listing", data: {children: [child]}}), 200) as IParsedSearch;
        expect(result.images[0].file_url).toBe(post.data.url);
    });

    it("never turns an oldest-first request into newest first", () => {
        expect(search(api, "subreddit:EarthPorn order:oldest")).not.toContain("/new.json");
        expect(search(api, "subreddit:EarthPorn sort:asc")).not.toContain("/new.json");
        expect(search(api, "subreddit:EarthPorn order:newest")).toContain("/r/EarthPorn/new.json?");
    });

    it("opens a crossposted gallery from its parent", () => {
        const parent = {
            id: "parent1", title: "Album", is_gallery: true, url: "https://www.reddit.com/gallery/parent1",
            gallery_data: {items: [{media_id: "m1"}, {media_id: "m2"}]},
            media_metadata: {
                m1: {s: {u: "https://i.redd.it/one.jpg", x: 800, y: 600}},
                m2: {s: {u: "https://i.redd.it/two.jpg", x: 640, y: 480}},
            },
        };
        const child = {kind: "t3", data: {id: "child1", title: "Album", url: "https://www.reddit.com/r/demo/comments/child1", crosspost_parent_list: [parent]}};
        const result = api.gallery!.parse(JSON.stringify([{kind: "Listing", data: {children: [child]}}]), 200) as IParsedGallery;
        expect(result).not.toHaveProperty("error");
        expect(result.images.map((i) => i.file_url)).toEqual(["https://i.redd.it/one.jpg", "https://i.redd.it/two.jpg"]);
    });
});
