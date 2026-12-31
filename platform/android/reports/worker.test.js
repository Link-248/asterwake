import {test} from "node:test";
import assert from "node:assert/strict";
import {gzipSync} from "node:zlib";
import worker, {ReportInbox} from "./worker.js";

const host = "https://example.org/";
const encode = s => gzipSync(s).toString("base64");
const jpg = Buffer.from([255, 216, 255, ...Array(40).fill(0), 255, 217]).toString("base64");
const report = {
    v: 1, id: "ABCD-EFGH", app: "2.0.4", title: "0400000000000000", game: "Test", what: "game",
    log: encode("sample\n"), gz: true, digest: "One line", model: "Phone", chip: "Test", ram: 4096,
    android: "15", driver: "System", played: 45, end: "crash", note: "```\n@someone", auto: false,
    pictures: [jpg, jpg]
};

function fixture(options = {}) {
    const db = new Map();
    const storage = {
        get: k => structuredClone(db.get(k)),
        put: (k, v) => db.set(k, structuredClone(v))
    };
    const env = {REPO: "owner/inbox", GITHUB_TOKEN: "fixture"};
    const calls = [], issues = [], files = new Map();
    function start() {
        const inbox = new ReportInbox({storage}, env);
        env.INBOX = {getByName: () => inbox};
        inbox.github = async (path, method = "GET", data) => {
            calls.push({path, method, data});
            if (path === "") return Response.json({private: !options.public, has_issues: true});
            if (method === "PUT") {
                assert.equal("sha" in data, false);
                if (options.conflict) {
                    options.conflict = false;
                    return new Response(null, {status: 409});
                }
                if (files.has(path)) return new Response(null, {status: 422});
                files.set(path, data.content);
                if (options.lostFile) {
                    options.lostFile = false;
                    throw new Error("connection lost");
                }
                return new Response(null, {status: 201});
            }
            if (method === "POST" && path === "/issues") {
                issues.push(data);
                if (options.lostIssue) throw new Error("lost response");
                return new Response(null, {status: 201});
            }
            if (path.startsWith("/issues?state=all")) return Response.json(issues);
            const file = files.get(path.split("?")[0]);
            if (file) return Response.json({type: "file", encoding: "base64",
                content: options.mismatch ? encode("other") : file + "\n"});
            throw new Error("unexpected request");
        };
    }
    start();
    function post(patch = {}, extra = {}) {
        const req = new Request(host, {method: "POST", headers: {"Content-Type": "application/json",
            "CF-Connecting-IP": "client"}, body: JSON.stringify({...report, ...patch}), ...extra});
        return worker.fetch(req, env);
    }
    return {post, env, files, issues, calls, start, db};
}

test("only append operations, private file links, literal note, digest and device facts", async () => {
    const {post, calls, files, issues} = fixture({conflict: true});
    const result = await post();
    assert.deepEqual(await result.json(), {ok: true, id: report.id});
    assert.equal(calls.filter(c => c.method === "PUT").length, 4);
    assert.equal(files.size, 3);
    assert.match([...files.keys()][0], /^\/contents\/reports\/\d{4}\/\d\d\/\d\d\/ABCD-EFGH\.log\.gz$/);
    assert.equal(issues.length, 1);
    const {labels, body} = issues[0];
    assert.deepEqual(labels, ["bug", "game", "crash"]);
    for (const text of ["Phone", "4096", "System", "45 s across runs", "<details>", "One line", "ABCD-EFGH-2.jpg"])
        assert.ok(body.includes(text));
    assert.ok(!body.includes("@someone") && !body.includes(report.log));
});

test("only a game crash receives the crash label, regardless of how it was sent", async () => {
    const {post, issues} = fixture();
    for (const [id, what, end] of [
        ["ABCD-ABCD", "game", "in-game snapshot"], ["ABCD-ABCE", "game", "low memory"],
        ["ABCD-ABCF", "prepare", "crash"], ["ABCD-ABCG", "game", "GPU loss"]
    ]) {
        assert.equal((await post({id, what, end})).status, 200);
        assert.deepEqual(issues.at(-1).labels, ["bug", what]);
    }
});

test("matching logs keep their own notes and pictures across report IDs and gzip settings", async () => {
    const {post, issues, files} = fixture();
    const sha = "aaf9ff488e0767da5ea1d56118e6f65a16c5633b0cefc1fa089bd3ab1810613d";
    const link = "https://github.com/owner/inbox/issues?q=is%3Aissue+in%3Abody+%22" + sha + "%22";
    assert.equal((await post()).status, 200);
    const log = gzipSync("sample\n", {level: 0}).toString("base64");
    assert.notEqual(log, report.log);
    const second = {id: "TEST-TEST", log, note: "After the pause menu", pictures: [jpg]};
    assert.deepEqual(await (await post(second)).json(), {ok: true, id: second.id});
    assert.equal(files.size, 5);
    for (const {body} of issues) assert.ok(body.includes(link));
    assert.ok(issues[1].body.includes(second.note) && issues[1].body.includes("TEST-TEST-1.jpg"));
    assert.ok(!issues[0].body.includes(second.note));
    assert.equal((await post({id: "MORE-DATA", log: encode("different\n")})).status, 200);
    assert.ok(!issues[2].body.includes(sha));
});

test("Prepare may fail before identification, preview releases and opted-in crashes", async () => {
    const {post, issues} = fixture();
    assert.equal((await post({app: "2.0.4-preview", what: "prepare", end: "identify", title: "", game: ""})).status, 200);
    assert.match(issues[0].title, /Prepare.*Asterwake/);
    assert.equal((await post({id: "AAAA-BBBB", auto: true, note: "", pictures: undefined})).status, 200);
    assert.ok(issues[1].labels.includes("crash"));
});

test("retries after a lost upload or issue response survive a restart and midnight", async () => {
    const {post, issues, start, files, db} = fixture({lostFile: true, lostIssue: true});
    db.set(report.id, {day: "2020/01/01", next: 0,
        fingerprint: Buffer.from(await crypto.subtle.digest("SHA-256",
            Buffer.from(JSON.stringify(report)))).toString("base64")});
    assert.equal((await post()).status, 503);
    start();
    assert.equal((await post()).status, 503);
    start();
    assert.equal((await post()).status, 200);
    assert.equal(files.size, 3);
    assert.ok([...files.keys()].every(k => k.includes("2020/01/01")));
    assert.equal(issues.length, 1);
    assert.equal((await post({note: "different"})).status, 409);
});

test("422 never treats unrelated contents as this report", async () => {
    const {post, issues} = fixture({lostFile: true, mismatch: true});
    assert.equal((await post()).status, 503);
    assert.equal((await post()).status, 409);
    assert.equal(issues.length, 0);
});

test("concurrent submissions share a receipt, rate limits apply per client", async () => {
    const {post, issues} = fixture();
    const responses = await Promise.all([post(), post(), post()]);
    assert.deepEqual(responses.map(r => r.status), [200, 200, 200]);
    for (let i = 0; i < 5; i++) assert.equal((await post()).status, 200);
    assert.equal((await post()).status, 429);
    assert.equal((await post({}, {headers: {"Content-Type": "application/json",
        "CF-Connecting-IP": "different"}})).status, 200);
    assert.equal(issues.length, 1);
});

test("reject bad inputs before GitHub, including oversize chunks and expanded gzip", async () => {
    for (const patch of [{v: 2}, {app: "2x0x4"}, {title: "../log"}, {game: "a\nb"}, {gz: false}, {log: "AAAA"},
        {log: encode("\0")}, {log: encode("a".repeat(524289))}, {id: "../AB-ABCD"}, {auto: true}, {auto: 1},
        {note: "x".repeat(1201)}, {pictures: [jpg, jpg, jpg]}, {pictures: [report.log]},
        {ram: -1}, {what: "edit"}, {path: "/foo"}, {repo: "other"}, {logHash: "forged"}]) {
        const {post, calls} = fixture();
        assert.ok([400, 413].includes((await post(patch)).status));
        assert.equal(calls.length, 0);
    }
    const {post, calls} = fixture();
    assert.equal((await post({}, {body: "x".repeat(819201)})).status, 413);
    assert.equal((await post({}, {headers: {}})).status, 415);
    assert.equal(calls.length, 0);
});

test("paused, unconfigured or public destination fails closed, no file access", async () => {
    const {post, env, calls, files} = fixture({public: true});
    env.PAUSED = "1";
    assert.equal((await post()).status, 503);
    delete env.PAUSED;
    assert.equal((await post()).status, 503);
    delete env.GITHUB_TOKEN;
    assert.equal((await post()).status, 503);
    assert.equal((await worker.fetch(new Request(host + "reports/x"), env)).status, 404);
    assert.equal((await worker.fetch(new Request(host, {method: "DELETE"}), env)).status, 405);
    assert.equal(await (await worker.fetch(new Request(host), env)).text(), "Asterwake reports");
    assert.equal(files.size, 0);
    assert.equal(calls.length, 1);
});
