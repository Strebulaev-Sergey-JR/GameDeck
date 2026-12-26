// Takes a player's report from the app and files it as an issue, so that the player needs no account.
// The token that may write issues stays here and never ships in the app.
//
// Setting up, once:
//   1. Make the repository named in wrangler.toml, private: the app tells players that only the
//      developers see a report.
//   2. Make a fine-grained token for that repository alone, with "Issues: read and write".
//   3. npx wrangler secret put GITHUB_TOKEN && npx wrangler deploy
//   4. Put the printed address into report_address in app/src/main/res/values/strings.xml.

const LIMIT = 80_000; // bytes of one request

export default {
  async fetch(request, env) {
    if (request.method !== 'POST') return answer(405);
    const from = request.headers.get('CF-Connecting-IP') ?? '';
    if (!(await env.REPORTS.limit({ key: from })).success) return answer(429);
    // The declared length is not to be trusted, so the body itself is measured.
    const body = await request.arrayBuffer();
    if (body.byteLength > LIMIT) return answer(413);
    let sent;
    try {
      sent = JSON.parse(new TextDecoder().decode(body));
    } catch {
      return answer(400);
    }
    const { title, message, report } = sent ?? {};
    if (![title, message, report].every((part) => typeof part === 'string') || !report) return answer(400);

    const filed = await fetch(`https://api.github.com/repos/${env.REPO}/issues`, {
      method: 'POST',
      headers: {
        Authorization: `Bearer ${env.GITHUB_TOKEN}`,
        Accept: 'application/vnd.github+json',
        'User-Agent': 'deviant-report',
      },
      body: JSON.stringify({
        title: title.replace(/[\s@]+/g, ' ').trim().slice(0, 100) || 'Report',
        // GitHub takes at most 65536 characters.
        body: [fenced(message.slice(0, 4000) || '(no message)'), fenced(report.slice(0, 55_000))].join('\n\n'),
      }),
    });
    if (filed.status !== 201) {
      console.log('GitHub answered', filed.status, await filed.text());
      return answer(502);
    }
    return Response.json({ number: (await filed.json()).number }, { status: 201 });
  },
};

const answer = (status) => new Response(null, { status });

// As written by the player: nothing in it mentions anybody or draws anything.
function fenced(text) {
  const longest = Math.max(2, ...(text.match(/`+/g) ?? []).map((run) => run.length));
  const fence = '`'.repeat(longest + 1);
  return `${fence}text\n${text}\n${fence}`;
}
