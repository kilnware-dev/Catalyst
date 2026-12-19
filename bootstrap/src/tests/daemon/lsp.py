"""LSP smoke test; run with a built Crucible executable as the sole argument."""
import json
import pathlib
import queue
import subprocess
import sys
import tempfile
import threading

exe = pathlib.Path(sys.argv[1]).resolve()

with tempfile.TemporaryDirectory() as directory:
    root = pathlib.Path(directory)
    main = root / "main.cb"
    api = root / "api.cb"
    manifest = root / "cinnabar.yaml"
    manifest.write_text("""version: "12-2026"
project:
  name: LSPTest
default_target: app
targets:
  app:
    type: executable
    entry: main.cb
  dep:
    type: static
    entry: dep/main.cb
    source-paths:
      - dep-src
""")
    text = 'include "api.cb"; import "api.cb";\nfn main() -> i32 { Thing item; return helper(2); }\n'
    old_api = "export fn helper(i32 n) -> i32 { return n; }\nexport class Thing { public: i32 value; }\n"
    main.write_text(text)
    api.write_text(old_api)
    dep = root / "dep" / "main.cb"
    unit = root / "dep-src" / "unit.cb"
    dep.parent.mkdir()
    unit.parent.mkdir()
    dep.write_text('module Dep { include "unit.cb"; import "unit.cb"; }')
    dep_text = "export fn answer() -> i32 { return 42; }"
    unit.write_text(dep_text)
    text = text.replace('import "api.cb";', 'import "api.cb"; include <dep>; import <Dep>;')
    text = text.replace("helper(2)", "helper(answer())")
    main.write_text(text)
    process = subprocess.Popen([str(exe), "--lsp", str(manifest)],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    messages = queue.Queue()

    def reader():
        try:
            while True:
                header = process.stdout.readline()
                if not header:
                    raise EOFError("server exited")
                assert header.startswith(b"Content-Length:"), header
                size = int(header.split(b":", 1)[1])
                assert process.stdout.readline() in (b"\r\n", b"\n")
                messages.put(json.loads(process.stdout.read(size)))
        except Exception as error:
            messages.put(error)

    threading.Thread(target=reader, daemon=True).start()

    def send(method, params=None, request_id=None):
        msg = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        if request_id is not None:
            msg["id"] = request_id
        body = json.dumps(msg).encode()
        process.stdin.write(f"Content-Length: {len(body)}\r\n\r\n".encode() + body)
        process.stdin.flush()

    def response(request_id):
        while True:
            msg = messages.get(timeout=30)
            if isinstance(msg, Exception):
                raise msg
            if msg.get("id") == request_id:
                assert "error" not in msg, msg
                return msg["result"]

    def opened(path, contents, version=1):
        send("textDocument/didOpen", {"textDocument": {
            "uri": path.as_uri(), "languageId": "cinnabar", "version": version, "text": contents}})

    def tokens(path, request_id):
        send("textDocument/semanticTokens/full", {"textDocument": {"uri": path.as_uri()}}, request_id)
        data = response(request_id)["data"]
        result = []
        line = column = 0
        assert len(data) % 5 == 0
        for i in range(0, len(data), 5):
            dl, dc, length, kind, modifiers = data[i:i+5]
            column = dc if dl else column + dc
            line += dl
            result.append((line, column, length, legend[kind], modifiers))
        return result

    try:
        send("initialize", {"capabilities": {}}, 1)
        capabilities = response(1)["capabilities"]
        assert capabilities["definitionProvider"] and capabilities["typeDefinitionProvider"]
        legend = capabilities["semanticTokensProvider"]["legend"]["tokenTypes"]
        send("initialized", {})
        opened(main, text)
        # No native library was built, yet module and symbol destinations
        # are real source files in the dependency's own search paths.
        assert not list(root.rglob("*.cbi"))
        for request_id, line, column, expected, start in (
            (30, 0, text.index("include <dep>"), dep, 0),
            (31, 0, text.index("import <Dep>"), dep, 7),
            (32, 1, text.splitlines()[1].index("answer"), unit, dep_text.index("answer")),
        ):
            send("textDocument/definition", {"textDocument": {"uri": main.as_uri()},
                 "position": {"line": line, "character": column}}, request_id)
            definition = response(request_id)
            assert definition["uri"] == expected.as_uri(), definition
            assert definition["range"]["start"] == {"line": 0, "character": start}, definition
        assert not list(root.rglob("*.cbi"))
        # Go to a file which is not yet open in the editor.
        for request_id, offset in ((25, text.index("include")), (26, text.index("api.cb")),
                                   (27, text.index("import")), (28, text.rindex("api.cb"))):
            send("textDocument/definition", {"textDocument": {"uri": main.as_uri()},
                 "position": {"line": 0, "character": offset}}, request_id)
            definition = response(request_id)
            assert definition["uri"] == api.as_uri(), definition
            assert definition["range"]["start"] == {"line": 0, "character": 0}, definition
        opened(api, old_api)
        assert any(token[3] == "function" and token[4] & 1 for token in tokens(api, 2))
        main_tokens = tokens(main, 3)
        assert any(token[3] == "function" and token[0] == 1 for token in main_tokens)
        assert any(token[3] == "controlKeyword" and token[0] == 1 for token in main_tokens)
        def goto(method, path, line, character, request_id):
            send(method, {"textDocument": {"uri": path.as_uri()},
                          "position": {"line": line, "character": character}}, request_id)
            return response(request_id)
        definition = goto("textDocument/definition", main, 1, text.splitlines()[1].index("helper"), 20)
        assert definition["uri"] == api.as_uri()
        assert definition["range"]["start"] == {"line": 0, "character": old_api.index("helper")}
        assert goto("textDocument/definition", main, 1, text.splitlines()[1].index("helper") + len("helper"), 29) == definition
        assert any(t[3] == "keyword" and t[2] == 3 for t in main_tokens)  # i32
        type_definition = goto("textDocument/typeDefinition", main, 1, text.splitlines()[1].index("item"), 23)
        assert type_definition["uri"] == api.as_uri()
        assert type_definition["range"]["start"] == {"line": 1, "character": 13}
        second_f12 = goto("textDocument/definition", main, 1, text.splitlines()[1].index("item"), 24)
        assert second_f12 == type_definition
        # Change the second buffer without saving. Its old version must not win.
        new_api = old_api.replace("helper", "changed")
        send("textDocument/didChange", {"textDocument": {"uri": api.as_uri(), "version": 2},
            "contentChanges": [{"range": {"start": {"line": 0, "character": 10},
                                          "end": {"line": 0, "character": 16}}, "text": "changed"}]})
        assert any(t[:4] == (0, 10, 7, "function") for t in tokens(api, 4))
        assert api.read_text() == old_api
        # The first document has its own version sequence.
        edited = text.replace("helper", "changed")
        send("textDocument/didChange", {"textDocument": {"uri": main.as_uri(), "version": 2},
                                      "contentChanges": [{"text": edited}]})
        assert any(t[2] == 7 and t[3] == "function" for t in tokens(main, 5))
        send("textDocument/didClose", {"textDocument": {"uri": api.as_uri()}})
        assert any(t[:4] == (0, 10, 6, "function") for t in tokens(api, 6))
        # Configuration is read again on a saved manifest notification, not IDE restart.
        manifest.write_text(manifest.read_text() + "  second:\n    type: executable\n    entry: main.cb\n")
        send("workspace/didChangeWatchedFiles", {"changes": [{"uri": manifest.as_uri(), "type": 2}]})
        send("cinnabar/configurations", {}, 21)
        config = response(21)
        assert "second" in config["targets"], config
        send("cinnabar/configure", {"target": "second"}, 22)
        assert response(22)["target"] == "second"
        send("shutdown", request_id=7)
        response(7)
        send("exit")
        assert process.wait(timeout=10) == 0
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
