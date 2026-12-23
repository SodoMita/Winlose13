#!/usr/bin/env python3
"""Keeps the translation catalogs in assets/i18n up to date.

    scripts/i18n.py                 add new strings to every catalog, drop unused
                                    ones and translate the .desktop entries
    scripts/i18n.py --check         fail if a catalog is incomplete or broken
    scripts/i18n.py --missing ru    list what a catalog still has to translate
    scripts/i18n.py --new de Deutsch 'nplurals=2; plural=n != 1;'

Strings are marked in the C sources with _("..."), N_("..."), tr_c("context",
"...") and tr_n("one %lld", "many %lld", n), and in the session's shell scripts
with msg '...'; the labels of labwc's menu.xml and the names and comments of the
.desktop files are picked up too. A "// i18n: ..." comment on the line before a string
is shown to translators.
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CATALOGS = os.path.join(ROOT, "assets", "i18n")
MARKERS = {"_": 1, "N_": 1, "tr": 1, "tr_c": 2, "tr_n": 2}
DESKTOP_KEYS = ("Name", "GenericName", "Comment")

TOKEN = re.compile(
    r"""(?P<comment>//[^\n]*|/\*.*?\*/)|(?P<string>"(?:\\.|[^"\\\n])*")|(?P<char>'(?:\\.|[^'\\\n])*')"""
    r"""|(?P<ident>[A-Za-z_]\w*)|(?P<other>\S)""",
    re.S,
)


def c_string(literal):
    """The text of a C string literal."""
    body = literal[1:-1]
    out = bytearray()
    i = 0
    simple = {"n": "\n", "t": "\t", "r": "\r", '"': '"', "\\": "\\", "'": "'"}
    while i < len(body):
        c = body[i]
        if c != "\\":
            out += c.encode()
            i += 1
            continue
        e = body[i + 1]
        if e == "x":
            m = re.match(r"[0-9a-fA-F]+", body[i + 2 :])
            out.append(int(m.group(), 16) & 0xFF)
            i += 2 + len(m.group())
        elif e == "u":
            out += chr(int(body[i + 2 : i + 6], 16)).encode()
            i += 6
        elif e in "01234567":
            m = re.match(r"[0-7]{1,3}", body[i + 1 :])
            out.append(int(m.group(), 8))
            i += 1 + len(m.group())
        else:
            out += simple.get(e, e).encode()
            i += 2
    return out.decode()


class Message:
    def __init__(self, context, msgid, plural):
        self.context, self.msgid, self.plural = context, msgid, plural
        self.refs, self.notes = [], []

    @property
    def key(self):
        return (self.context, self.msgid)


def add(found, context, msgid, plural, ref, note):
    m = found.get((context, msgid))
    if not m:
        m = found[(context, msgid)] = Message(context, msgid, plural)
    if plural and not m.plural:
        sys.exit(f"{ref}: {msgid!r} is used both with and without a plural")
    m.refs.append(ref)
    if note and note not in m.notes:
        m.notes.append(note)


def scan_c(path, found):
    rel = os.path.relpath(path, ROOT)
    text = open(path, encoding="utf-8").read()
    tokens, notes = [], {}
    for m in TOKEN.finditer(text):
        line = text.count("\n", 0, m.start()) + 1
        if m.lastgroup == "comment":
            c = m.group().lstrip("/* ")
            if c.startswith("i18n:"):
                notes[line + m.group().count("\n")] = c[5:].strip(" */")
            continue
        tokens.append((m.lastgroup, m.group(), line))
    i = 0
    while i < len(tokens) - 2:
        kind, value, line = tokens[i]
        if kind == "ident" and value in MARKERS and tokens[i + 1][1] == "(" and tokens[i + 2][0] == "string":
            j, args = i + 2, []
            while len(args) < MARKERS[value] and tokens[j][0] == "string":
                s = ""
                while tokens[j][0] == "string":
                    s += c_string(tokens[j][1])
                    j += 1
                args.append(s)
                if len(args) < MARKERS[value] and tokens[j][1] == ",":
                    j += 1
            if len(args) == MARKERS[value]:
                note = notes.get(line - 1) or notes.get(line)
                ref = f"{rel}:{line}"
                if value == "tr_c":
                    add(found, args[0], args[1], None, ref, note)
                elif value == "tr_n":
                    add(found, None, args[0], args[1], ref, note)
                else:
                    add(found, None, args[0], None, ref, note)
            i = j
            continue
        i += 1


def scan_session(found):
    """Shell scripts mark strings with msg '...', and labwc's menu has labels."""
    for path in sorted(glob.glob(os.path.join(ROOT, "session", "bin", "*"))):
        rel = os.path.relpath(path, ROOT)
        for n, line in enumerate(open(path, encoding="utf-8"), 1):
            for m in re.finditer(r"""\bmsg (?:'([^']*)'|"([^"$\\]*)")""", line):
                add(found, None, m.group(1) or m.group(2), None, f"{rel}:{n}", None)
    path = os.path.join(ROOT, "session", "labwc", "menu.xml")
    rel = os.path.relpath(path, ROOT)
    for n, line in enumerate(open(path, encoding="utf-8"), 1):
        m = re.search(r'label="([^"]*)"', line)
        if m:
            add(found, "window menu", m.group(1), None, f"{rel}:{n}", None)


def desktop_files():
    return sorted(glob.glob(os.path.join(ROOT, "session", "*.desktop"))
                  + glob.glob(os.path.join(ROOT, "session", "applications", "*.desktop"))
                  + glob.glob(os.path.join(ROOT, "session", "xsessions", "*.desktop")))


def scan_desktop(path, found):
    rel = os.path.relpath(path, ROOT)
    for n, line in enumerate(open(path, encoding="utf-8"), 1):
        key, eq, value = line.rstrip("\n").partition("=")
        # The product name is not translated.
        if eq and key in DESKTOP_KEYS and value and not value.startswith("Winlose13 (") and value != "Winlose13":
            add(found, "desktop", value, None, f"{rel}:{n}", None)


def messages():
    found = {}
    for path in sorted(glob.glob(os.path.join(ROOT, "src", "**", "*.c"), recursive=True)):
        scan_c(path, found)
    scan_session(found)
    for path in desktop_files():
        scan_desktop(path, found)
    return found


# ---------------------------------------------------------------- PO files


def quote(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t") + '"'


def po_string(keyword, s):
    if "\n" not in s[:-1]:
        return f"{keyword} {quote(s)}\n"
    parts = s.split("\n")
    lines = [p + "\n" for p in parts[:-1]] + ([parts[-1]] if parts[-1] else [])
    return f'{keyword} ""\n' + "".join(quote(l) + "\n" for l in lines)


def read_po(path):
    """Header text and {(context, msgid): entry} of a catalog."""
    entries, header = {}, None
    text = open(path, encoding="utf-8").read()
    for block in re.split(r"\n\s*\n", text):
        entry = {"context": None, "id": None, "plural": None, "str": {}, "comments": [], "fuzzy": False}
        last = None
        for line in block.split("\n"):
            line = line.strip()
            if not line:
                continue
            if line.startswith("#"):
                if line.startswith("#,") and "fuzzy" in line:
                    entry["fuzzy"] = True
                elif not line.startswith(("#:", "#.", "#,")):
                    entry["comments"].append(line)
                continue
            m = re.match(r'(msgctxt|msgid_plural|msgid|msgstr(?:\[(\d)\])?)?\s*(".*")$', line)
            if not m:
                sys.exit(f"{path}: cannot read {line!r}")
            keyword, index, value = m.group(1), m.group(2), c_string(m.group(3))
            if keyword:
                if keyword.startswith("msgstr"):
                    last = ("str", int(index or 0))
                    entry["str"][last[1]] = value
                else:
                    last = {"msgctxt": "context", "msgid": "id", "msgid_plural": "plural"}[keyword]
                    entry[last] = value
            elif isinstance(last, tuple):
                entry["str"][last[1]] += value
            else:
                entry[last] += value
        if entry["id"] is None:
            continue
        if entry["id"] == "" and entry["context"] is None:
            header = entry["str"].get(0, "")
        else:
            entries[(entry["context"], entry["id"])] = entry
    if header is None:
        sys.exit(f"{path}: no header")
    return header, entries


def nplurals(header):
    m = re.search(r"nplurals=(\d+)", header)
    return int(m.group(1)) if m else 2


def write_po(path, header, found, entries):
    name = os.path.basename(path)
    out = [f"# Winlose13 translation: {name}\n# Update with scripts/i18n.py\n", po_string("msgid", ""),
           po_string("msgstr", header)]
    forms = nplurals(header)
    for key, m in found.items():
        e = entries.get(key)
        out.append("\n")
        out += [c + "\n" for c in (e["comments"] if e else [])]
        out += [f"#. {n}\n" for n in m.notes]
        out.append("#: " + " ".join(m.refs[:3]) + "\n")
        if e and e["fuzzy"]:
            out.append("#, fuzzy\n")
        if m.context:
            out.append(po_string("msgctxt", m.context))
        out.append(po_string("msgid", m.msgid))
        strs = e["str"] if e else {}
        if m.plural:
            out.append(po_string("msgid_plural", m.plural))
            out += [po_string(f"msgstr[{i}]", strs.get(i, "")) for i in range(forms)]
        else:
            out.append(po_string("msgstr", strs.get(0, "")))
    open(path, "w", encoding="utf-8").write("".join(out))


CONVERSION = re.compile(r"%(?:(\d)\$)?[-+#0']*\d*(?:\.(\*|\d*))?(hh|h|ll|l|z|j|t|L)?([diouxXeEfFgGaAcsp%])")


def arguments(fmt):
    """The argument types a printf format takes, or None if it is not one."""
    out, at = {}, 0
    for m in CONVERSION.finditer(fmt):
        if m.group(4) == "%":
            continue
        if m.group(2) == "*":
            out[at] = "*"
            at += 1
        i = int(m.group(1)) - 1 if m.group(1) else at
        if not m.group(1):
            at += 1
        conv = "d" if m.group(4) == "i" else m.group(4)
        if out.setdefault(i, (m.group(3) or "") + conv) != (m.group(3) or "") + conv:
            return None
    if "%" in CONVERSION.sub("", fmt):
        return None
    if sorted(out) != list(range(len(out))):
        return None
    return [out[i] for i in range(len(out))]


def problems(path, found):
    header, entries = read_po(path)
    forms = nplurals(header)
    issues = []
    for key, m in found.items():
        e = entries.get(key)
        strs = [e["str"].get(i, "") for i in range(forms if m.plural else 1)] if e else []
        if not e or not all(strs) or e["fuzzy"]:
            context = f" [{m.context}]" if m.context else ""
            issues.append(f"untranslated: {m.msgid!r}{context}")
            continue
        original = m.plural or m.msgid
        want = arguments(original)
        if want is None:
            continue
        for s in strs:
            got = arguments(s)
            if got is None or got != want[: len(got)]:
                issues.append(f"format does not match: {m.msgid!r} -> {s!r}")
            elif len(got) != len(want) and not m.plural:
                issues.append(f"argument left out: {m.msgid!r} -> {s!r}")
    issues += [f"no longer used: {k[1]!r}" for k in entries if k not in found]
    return issues


# ------------------------------------------------------------ .desktop files


def translate_desktop(found):
    catalogs = {os.path.basename(p)[:-3]: read_po(p)[1] for p in sorted(glob.glob(os.path.join(CATALOGS, "*.po")))}
    for path in desktop_files():
        lines = open(path, encoding="utf-8").read().splitlines()
        out = []
        for line in lines:
            key = line.split("=", 1)[0]
            if "[" in key and key.split("[")[0] in DESKTOP_KEYS:
                continue  # rewritten below
            out.append(line)
            value = line.split("=", 1)[1] if "=" in line else ""
            if key in DESKTOP_KEYS:
                for lang, entries in catalogs.items():
                    e = entries.get(("desktop", value))
                    if e and e["str"].get(0) and not e["fuzzy"]:
                        out.append(f"{key}[{lang}]={e['str'][0]}")
        open(path, "w", encoding="utf-8").write("\n".join(out) + "\n")


def main(argv):
    found = messages()
    catalogs = sorted(glob.glob(os.path.join(CATALOGS, "*.po")))
    if argv[:1] == ["--check"]:
        failed = 0
        for path in catalogs:
            for issue in problems(path, found):
                print(f"{os.path.basename(path)}: {issue}")
                failed += 1
        print(f"{len(found)} strings, {len(catalogs)} catalogs, {failed} problems")
        return 1 if failed else 0
    if argv[:1] == ["--missing"]:
        path = os.path.join(CATALOGS, argv[1] + ".po")
        print("\n".join(problems(path, found)) or "nothing")
        return 0
    if argv[:1] == ["--new"]:
        code, name, plural = argv[1:4]
        os.makedirs(CATALOGS, exist_ok=True)
        path = os.path.join(CATALOGS, code + ".po")
        header = (f"Language: {code}\nX-Language-Name: {name}\nContent-Type: text/plain; charset=UTF-8\n"
                  f"Content-Transfer-Encoding: 8bit\nPlural-Forms: {plural}\n")
        write_po(path, header, found, {})
        print(f"{path}: {len(found)} strings to translate")
        return 0
    if argv:
        print(__doc__)
        return 2
    for path in catalogs:
        header, entries = read_po(path)
        unused = [k[1] for k in entries if k not in found]
        write_po(path, header, found, entries)
        missing = sum(1 for m in found.values()
                      if not entries.get(m.key) or not entries[m.key]["str"].get(0))
        print(f"{os.path.basename(path)}: {len(found)} strings, {missing} untranslated, {len(unused)} dropped")
    translate_desktop(found)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
