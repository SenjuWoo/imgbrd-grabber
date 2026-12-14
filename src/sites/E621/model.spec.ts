import { makeGrabber } from "../test-utils";
import { source } from "./model";

// Markup below is a trimmed copy of what e621.net answers today.
describe("E621", () => {
    beforeAll(makeGrabber);

    describe("Regex API", () => {
        const parse = (src: string) => source.apis.html.search.parse(src, 200) as any;

        it("reads an image from the current article markup", () => {
            const article = '<article class="thumbnail rating-safe blacklistable" data-id="6928405" data-flags="" data-tags="anthro solo" data-rating="s" data-file-ext="png" data-width="1040" data-height="1384" data-size="1652075" data-created-at="&quot;2026-12-14T02:21:18.928-05:00&quot;" data-uploader="Elrobagudis777" data-uploader-id="2526646" data-score="0" data-fav-count="0" data-is-favorited="false" data-vote="0" data-comment-count="0" data-pools="" data-md5="6cc4f38ef565207e5e777ffe1476ef06" data-preview-url="https://static1.e621.net/data/preview/6c/c4/6cc4f38ef565207e5e777ffe1476ef06.jpg" data-preview-webp="https://static1.e621.net/data/preview/6c/c4/6cc4f38ef565207e5e777ffe1476ef06.webp" data-sample-url="https://static1.e621.net/data/sample/6c/c4/6cc4f38ef565207e5e777ffe1476ef06.jpg" data-file-url="https://static1.e621.net/data/6c/c4/6cc4f38ef565207e5e777ffe1476ef06.png" data-preview-width="256" data-preview-height="341"></article>';
            const res = parse(article);
            expect(res.images.length).toEqual(1);
            expect(res.images[0].id).toEqual(6928405);
            expect(res.images[0].md5).toEqual("6cc4f38ef565207e5e777ffe1476ef06");
            expect(res.images[0].file_url).toEqual("https://static1.e621.net/data/6c/c4/6cc4f38ef565207e5e777ffe1476ef06.png");
            expect(res.images[0].preview_url).toEqual("https://static1.e621.net/data/preview/6c/c4/6cc4f38ef565207e5e777ffe1476ef06.jpg");
            expect(res.images[0].sample_url).toEqual("https://static1.e621.net/data/sample/6c/c4/6cc4f38ef565207e5e777ffe1476ef06.jpg");
            expect(res.images[0].width).toEqual("1040");
            expect(res.images[0].height).toEqual("1384");
            expect(res.images[0].author).toEqual("Elrobagudis777");
        });

        it("reads the total page count from the current pagination", () => {
            const res = parse('<nav class="pagination numbered" aria-label="Pagination" data-total="750" data-current="1"></nav>');
            expect(res.pageCount).toEqual("750");
        });

        it("still reads the old article markup", () => {
            const article = '<article id="post_1" class="thumbnail" data-id="12345" data-has-sound="false" data-tags="one two" data-rating="q" data-flags="" data-uploader-id="99" data-uploader="someone" data-file-url="https://static1.e621.net/data/aa/bb/aabbccdd.jpg" data-large-file-url="https://static1.e621.net/data/sample/aa/bb/aabbccdd.jpg" data-preview-file-url="https://static1.e621.net/data/preview/aa/bb/aabbccdd.jpg">';
            const res = parse(article);
            expect(res.images.length).toEqual(1);
            expect(String(res.images[0].id_2 ?? res.images[0].id)).toEqual("12345");
        });
    });
});
