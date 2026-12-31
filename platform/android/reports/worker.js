// One private inbox per repository. Only the server chooses the repo, branch, file names and labels.
const APP = /^2\.\d{1,3}\.\d{1,5}(?:-preview)?$/;
const ID = /^[A-Z2-9]{4}-[A-Z2-9]{4}$/;
const MAX_BODY = 800 * 1024;
const MAX_FILE = 192 * 1024;
const HOUR = 3600 * 1000;

function unavailable() {
    return Response.json({error: "retry"}, {status: 503, headers: {"Retry-After": "900"}});
}

export default {
    async fetch(request, env) {
        const url = new URL(request.url);
        if (url.pathname !== "/" || url.search) return new Response(null, {status: 404});
        if (request.method === "GET") return new Response("Asterwake reports");
        if (request.method !== "POST") return new Response(null, {status: 405, headers: {Allow: "GET, POST"}});
        if (env.PAUSED === "1" || !env.GITHUB_TOKEN || !/^[\w-]+\/[\w.-]+$/.test(env.REPO || "") ||
            !/^[\w.-]+$/.test(env.BRANCH || "main")) return unavailable();
        if (!/^application\/json(?:\s*;|$)/i.test(request.headers.get("content-type") || "") ||
            request.headers.has("content-encoding")) return new Response(null, {status: 415});
        if (Number(request.headers.get("content-length")) > MAX_BODY) return new Response(null, {status: 413});
        try {
            return await env.INBOX.getByName(env.REPO).fetch(request);
        } catch {
            return unavailable();
        }
    }
};

class Invalid extends Error {
    constructor(status = 400) {
        super();
        this.status = status;
    }
}

// Check the bytes actually received, including chunked requests and decompressed log data.
async function bounded(stream, limit) {
    const chunks = [];
    let size = 0;
    for await (const chunk of stream) {
        size += chunk.byteLength;
        if (size > limit) throw new Invalid(413);
        chunks.push(chunk);
    }
    return new Uint8Array(await new Blob(chunks).arrayBuffer());
}

function decode(s) {
    if (typeof s !== "string" || !s.length || s.length > MAX_FILE * 4 / 3 ||
        s.length % 4 || /[^A-Za-z0-9+/=]/.test(s)) throw new Invalid();
    return Uint8Array.fromBase64(s);
}

const text = {id: 9, app: 24, title: 16, game: 128, what: 7, digest: 4096, model: 128, chip: 128,
    android: 64, driver: 256, end: 128, note: 1200};
const fields = new Set([...Object.keys(text), "v", "ram", "played", "auto", "gz", "log", "pictures"]);

async function parse(bytes) {
    const p = JSON.parse(new TextDecoder("utf-8", {fatal: true}).decode(bytes));
    if (!p || p.v !== 1 || Object.keys(p).some(k => !fields.has(k))) throw new Invalid();
    for (const [name, max] of Object.entries(text)) {
        if (typeof p[name] !== "string" || p[name].length > max ||
            /[\x00-\x09\x0b-\x1f\x7f\u202a-\u202e\u2066-\u2069]/.test(p[name]) ||
            (name !== "note" && name !== "digest" && p[name].includes("\n"))) throw new Invalid();
    }
    if (!APP.test(p.app) || !ID.test(p.id) || !["game", "prepare"].includes(p.what) ||
        (!/^[0-9A-F]{16}$/.test(p.title) && !(p.what === "prepare" && p.title === "")) ||
        !Number.isSafeInteger(p.played) || p.played < 0 || p.played > 1e10 ||
        !Number.isSafeInteger(p.ram) || p.ram < 0 || p.ram > 1048576 ||
        typeof p.auto !== "boolean" || p.gz !== true) throw new Invalid();
    if (p.pictures === undefined) p.pictures = [];
    if (!Array.isArray(p.pictures) || p.pictures.length > 2 ||
        (p.auto && (p.what !== "game" || p.end !== "crash" || p.note || p.pictures.length))) throw new Invalid();
    for (const encoded of p.pictures) {
        const jpg = decode(encoded);
        if (jpg.length < 32 || jpg[0] !== 255 || jpg[1] !== 216 || jpg[2] !== 255 ||
            jpg.at(-2) !== 255 || jpg.at(-1) !== 217) throw new Invalid();
    }
    const stream = new Blob([decode(p.log)]).stream().pipeThrough(new DecompressionStream("gzip"));
    const log = await bounded(stream, 512 * 1024);
    if (!log.length || log.includes(0)) throw new Invalid();
    new TextDecoder("utf-8", {fatal: true}).decode(log);
    // Group the actual log, independently of its gzip header, report ID, note or pictures.
    // The retry receipt still covers the entire original request.
    const hash = await crypto.subtle.digest("SHA-256", log);
    p.logHash = Array.from(new Uint8Array(hash), b => b.toString(16).padStart(2, "0")).join("");
    return p;
}

function issue(p, path, repo, branch, marker) {
    const kind = p.what === "prepare" ? "Prepare" : "Game";
    // Keep untrusted text inside code blocks so notes and logs cannot inject Markdown or mentions.
    const clean = s => s.replaceAll("`", "'").replaceAll("@", "＠");
    const block = s => "```text\n" + clean(s) + "\n```";
    const facts = [
        `Asterwake ${p.app}   ${p.title}   ${p.auto ? "Automatic" : "Manual"}`,
        `Device    ${p.model}   ${p.chip}   ${p.ram} MiB   Android ${p.android}`,
        `Driver    ${p.driver}`,
        `Played    ${p.played} s across runs   End: ${p.end}`
    ];
    const link = `https://github.com/${repo}/blob/${branch}/${path}`;
    const files = [`[Log](${link}.log.gz)`, ...p.pictures.map((_, i) => `[Screenshot ${i+1}](${link}-${i+1}.jpg)`)];
    const matches = `https://github.com/${repo}/issues?q=is%3Aissue+in%3Abody+%22${p.logHash}%22`;
    files.push(`[Matching logs](${matches})`);
    return {
        title: `[${kind}] ${clean(p.game.trim() || p.title || "Asterwake")} · ${clean(p.end)} · ${p.id}`,
        labels: ["bug", p.what, ...(p.what === "game" && p.end === "crash" ? ["crash"] : [])],
        body: [marker, p.note && block(p.note), block(facts.join("\n")), files.join(" · "),
            "<details><summary>Diagnostic summary</summary>", block(p.digest),
            `Log SHA-256: \`${p.logHash}\``, "</details>"].filter(Boolean).join("\n\n")
    };
}

export class ReportInbox {
    constructor(ctx, env) {
        this.storage = ctx.storage;
        this.env = env;
        this.branch = env.BRANCH || "main";
        this.hits = new Map();
        this.writes = Promise.resolve();
        this.active = 0;
    }

    // Keep IPs only in memory. All isolates for this repo use the same inbox.
    limited(ip) {
        const hour = Math.floor(Date.now() / HOUR);
        if (hour !== this.hour) {
            this.hour = hour;
            this.hits.clear();
            this.count = 0;
        }
        const hits = this.hits.get(ip) || 0;
        if (hits >= 8 || this.count >= 100 || (!hits && this.hits.size >= 4096)) return true;
        this.hits.set(ip, hits + 1);
        return false;
    }

    async fetch(request) {
        if (this.active >= 6) return unavailable();
        if (this.limited(request.headers.get("CF-Connecting-IP"))) {
            return Response.json({error: "limited"}, {status: 429, headers: {"Retry-After": "3600"}});
        }
        this.active++;
        try {
            let bytes, p;
            try {
                bytes = await bounded(request.body, MAX_BODY);
                p = await parse(bytes);
            } catch (e) {
                return Response.json({error: "invalid"}, {status: e.status || 400});
            }
            const hash = await crypto.subtle.digest("SHA-256", bytes);
            const fingerprint = btoa(String.fromCharCode(...new Uint8Array(hash)));
            // Serialize commits to one branch, including concurrent retries from different devices.
            const write = this.writes.then(() => this.save(p, fingerprint));
            this.writes = write.catch(() => {});
            await write;
            return Response.json({ok: true, id: p.id});
        } catch (e) {
            if (!(e instanceof Invalid)) console.warn("Submission deferred", e.name);
            return e instanceof Invalid ? Response.json({error: "conflict"}, {status: e.status}) : unavailable();
        } finally {
            this.active--;
        }
    }

    async github(path, method = "GET", data) {
        const response = await fetch(`https://api.github.com/repos/${this.env.REPO}${path}`, {
            method, redirect: "manual",
            headers: {
                Authorization: `Bearer ${this.env.GITHUB_TOKEN}`,
                "User-Agent": "Asterwake-reports",
                Accept: "application/vnd.github+json",
                "Content-Type": "application/json"
            },
            body: data && JSON.stringify(data),
            signal: AbortSignal.timeout(15000)
        });
        if (!response.ok && !(method === "PUT" && [409, 422].includes(response.status))) {
            // Diagnostic codes only. Never log request data, file paths or upstream response text.
            console.warn("GitHub", method, path ? "report" : "repository", response.status);
            throw new Error();
        }
        return response;
    }

    async create(path, content) {
        const url = "/contents/" + path;
        for (let n = 0; n < 3; n++) {
            // Never include a previous blob SHA. A retry must never replace an existing file.
            const r = await this.github(url, "PUT", {message: "Report " + path, branch: this.branch, content});
            if (r.status === 201) return;
            if (r.status === 422) {
                // Validation failure alone does not prove this is our file.
                const old = await (await this.github(url + "?ref=" + this.branch)).json();
                if (old.type === "file" && old.encoding === "base64" &&
                    old.content.replace(/\s/g, "") === content) return;
                throw new Invalid(409);
            }
            if (r.status !== 409) break;
            await new Promise(resolve => setTimeout(resolve, 150 * (n + 1)));
        }
        throw new Error();
    }

    async alreadyOpened(marker, since) {
        // Only after an ambiguous POST. Include closed issues and never forward their contents.
        const query = "/issues?state=all&per_page=100&sort=updated&direction=asc&since=" + encodeURIComponent(since);
        for (let page = 1; page <= 10; page++) {
            const issues = await (await this.github(query + "&page=" + page)).json();
            if (issues.some(i => i.body?.startsWith(marker))) return true;
            if (issues.length < 100) return false;
        }
        throw new Error();
    }

    async save(p, fingerprint) {
        // Durable receipts contain no report text, attachments or IP addresses. Keep the original
        // UTC day through network failures, midnight, eviction and Worker upgrades.
        let receipt = await this.storage.get(p.id);
        if (receipt && receipt.fingerprint !== fingerprint) throw new Invalid(409);
        if (receipt?.done) return;
        this.count++;
        const repo = await (await this.github("")).json();
        if (repo.private !== true || !repo.has_issues || repo.archived) {
            console.warn("A private repository with Issues enabled is required");
            throw new Error();
        }
        if (!receipt) {
            receipt = {fingerprint, day: new Date().toISOString().slice(0, 10).replaceAll("-", "/"), next: 0};
            await this.storage.put(p.id, receipt);
        }
        const path = `reports/${receipt.day}/${p.id}`;
        const files = [[path + ".log.gz", p.log], ...p.pictures.map((s, i) => [`${path}-${i+1}.jpg`, s])];
        while (receipt.next < files.length) {
            await this.create(...files[receipt.next]);
            receipt.next++;
            await this.storage.put(p.id, receipt);
        }
        const marker = `<!-- Asterwake ${p.id} -->`;
        if (!receipt.opening || !await this.alreadyOpened(marker, receipt.opening)) {
            receipt.opening = new Date(Date.now() - 60000).toISOString();
            await this.storage.put(p.id, receipt);
            const data = issue(p, path, this.env.REPO, this.branch, marker);
            if ((await this.github("/issues", "POST", data)).status !== 201) throw new Error();
        }
        await this.storage.put(p.id, {fingerprint, done: true});
    }
}
