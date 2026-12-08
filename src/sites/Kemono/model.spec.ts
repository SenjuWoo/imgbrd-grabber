import { makeGrabber, search } from "../test-utils";
import { source } from "./model";

describe("Kemono", () => {
    beforeAll(makeGrabber);
    const api = source.apis.json;

    it("builds the search URL", () => {
        expect((search(api, "forest", 2) as IRequest).url).toBe("/api/v1/posts?o=10&q=forest");
    });

    it("reports an error answer instead of an empty page", () => {
        expect(api.search.parse(JSON.stringify({error: "Rate limited"}), 429)).toEqual({error: "Rate limited"});
        expect(api.search.parse("<html>DDoS-Guard</html>", 403)).toHaveProperty("error");
        expect(api.gallery!.parse(JSON.stringify({error: "Not Found"}), 404)).toEqual({error: "Not Found"});
    });

    it("still reads a plain list and the wrapped format", () => {
        const post = {id: "1", user: "u", service: "patreon", title: "Post", file: {path: "/a/b.png"}, attachments: []};
        expect((api.search.parse(JSON.stringify([post]), 200) as IParsedSearch).images).toHaveLength(1);
        expect((api.search.parse(JSON.stringify({posts: [post], count: 7}), 200) as IParsedSearch).imageCount).toBe(7);
    });
});
