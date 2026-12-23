"""Ask for radio.log on bug reports that came without one, and close them if none comes.

Called by .github/workflows/needs-log.yml:
  needs_log.py check <issue number>   a bug report was opened or edited, or got a comment
  needs_log.py sweep                  every 3 hours: close reports still without a log after DAYS days

A bug report has a log when the issue or any comment has an attached .log / .txt / .zip file, or pasted log
text (lines like "[12:34:56] custom-radio: ..."). Without one it gets the "needs log" label and one comment;
with one the label comes off again. Issues by the repo's owner and collaborators are left alone.
Everything in issues is written by other people: it is only searched for links and text, never run.
"""
import calendar
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request

REPO = os.environ["GITHUB_REPOSITORY"]
API = os.environ.get("GITHUB_API_URL", "https://api.github.com")
TOKEN = os.environ["GH_TOKEN"]

LABEL = "needs log"
DAYS = 1
MARK = "<!-- needs-log -->"
MARK_CLOSED = "<!-- needs-log closed -->"
STAFF = {"OWNER", "MEMBER", "COLLABORATOR"}

ATTACHED = re.compile(
    r"https://github\.com/(?:user-attachments/files|" + re.escape(REPO) + r"/files)/\d+/[^\s)\]\"'<>]+\.(?:log|txt|zip)\b",
    re.I,
)
PASTED = re.compile(r"\[\d\d:\d\d:\d\d\] (?:custom-radio|native radio|world mix|logo|stations):")

ASK = MARK + """
Thanks for the report! There's no **radio.log** here yet, and without it most problems can't be found.

1. Play until the problem happens, then close the game.
2. Open your runner's VISE `plugins` folder, then the **gta6-custom-radio** folder (next to `gta6-custom-radio.asi`).
3. Drag **radio.log** into a comment here and wait for the upload to finish.

If no log is added within {days} day{s}, this issue is closed automatically. You can always reopen it with the log.
""".format(days=DAYS, s="" if DAYS == 1 else "s")

CLOSE = MARK + MARK_CLOSED + """
Closing because no radio.log was added. If the problem is still there, reopen this issue (or open a new one) with your radio.log attached.
"""


def call(method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(API + path, data=data, method=method, headers={
        "Authorization": "Bearer " + TOKEN,
        "Accept": "application/vnd.github+json",
        "X-GitHub-Api-Version": "2022-11-28",
        "Content-Type": "application/json",
    })
    with urllib.request.urlopen(req, timeout=60) as r:
        raw = r.read()
    return json.loads(raw) if raw else None


def pages(path):
    sep = "&" if "?" in path else "?"
    page = 1
    while True:
        items = call("GET", f"{path}{sep}per_page=100&page={page}")
        yield from items
        if len(items) < 100:
            return
        page += 1


def has_log(text):
    return bool(text) and (ATTACHED.search(text) is not None or PASTED.search(text) is not None)


def labels(issue):
    return {l["name"] for l in issue.get("labels", [])}


def is_report(issue):
    return "pull_request" not in issue and "bug" in labels(issue) and issue.get("author_association") not in STAFF


def ensure_label():
    try:
        call("POST", f"/repos/{REPO}/labels",
             {"name": LABEL, "color": "d93f0b", "description": "Bug report waiting for its radio.log"})
    except urllib.error.HTTPError as e:
        if e.code != 422:   # 422: the label is there already
            raise


def bot_comment(comments):
    """The comment this workflow posted asking for the log, or None. A closing comment after it (the issue was
    reopened still without a log) means the ask starts again."""
    ours = [c for c in comments if MARK in (c.get("body") or "") and c["user"]["type"] == "Bot"]
    if not ours or MARK_CLOSED in ours[-1]["body"]:
        return None
    return ours[-1]


def check(number):
    issue = call("GET", f"/repos/{REPO}/issues/{number}")
    if issue["state"] != "open" or not is_report(issue):
        print(f"#{number}: not an open bug report from a user, left alone")
        return
    comments = list(pages(f"/repos/{REPO}/issues/{number}/comments"))
    found = has_log(issue.get("body")) or any(has_log(c.get("body")) for c in comments)
    if found:
        if LABEL in labels(issue):
            call("DELETE", f"/repos/{REPO}/issues/{number}/labels/{urllib.request.quote(LABEL)}")
            print(f"#{number}: log found, label removed")
        else:
            print(f"#{number}: log found")
        return
    if LABEL not in labels(issue):
        ensure_label()
        call("POST", f"/repos/{REPO}/issues/{number}/labels", {"labels": [LABEL]})
    if bot_comment(comments) is None:
        call("POST", f"/repos/{REPO}/issues/{number}/comments", {"body": ASK})
        print(f"#{number}: no log, asked for one")
    else:
        print(f"#{number}: still no log (asked already)")


def stamp(iso):
    return calendar.timegm(time.strptime(iso, "%Y-%m-%dT%H:%M:%SZ"))


def sweep():
    now = time.time()
    for issue in pages(f"/repos/{REPO}/issues?state=open&labels={urllib.request.quote(LABEL)}"):
        if not is_report(issue):
            continue
        number = issue["number"]
        comments = list(pages(f"/repos/{REPO}/issues/{number}/comments"))
        if has_log(issue.get("body")) or any(has_log(c.get("body")) for c in comments):
            check(number)   # a log came in an edit the event missed: take the label off
            continue
        asked = bot_comment(comments)
        if asked is None:
            continue   # labelled by hand: never closed by this workflow
        days = (now - stamp(asked["created_at"])) / 86400
        # The time the ask itself gave (asks from before a change of DAYS keep their own).
        said = re.search(r"within (\d+) day", asked["body"])
        wait = int(said.group(1)) if said else DAYS
        if days < wait:
            print(f"#{number}: waiting for a log ({days:.1f} of {wait} days)")
            continue
        call("POST", f"/repos/{REPO}/issues/{number}/comments", {"body": CLOSE})
        call("PATCH", f"/repos/{REPO}/issues/{number}", {"state": "closed", "state_reason": "not_planned"})
        print(f"#{number}: closed, no log after {days:.1f} days")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "check" and sys.argv[2].isdigit():
        check(int(sys.argv[2]))
    elif len(sys.argv) == 2 and sys.argv[1] == "sweep":
        sweep()
    else:
        sys.exit("usage: needs_log.py check <issue number> | sweep")
