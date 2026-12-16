# Native window example (implementation draft)

This is the intended Windows x86-64 binding and consumer, not a passing test.
The existing compiler cannot compile it yet. Required compiler work:

- Incomplete class declarations and scoped enums, including explicit casts and
  preservation of arbitrary underlying values (BOOL and message identifiers).
- Function type semantics, address formation, system ABI definitions, indirect
  calls and CBI support. crucible-001 only parses function types.
- UTF-16 null-terminated wide string lowering (the example uses L literals,
  whose code-unit selection remains an open specification item).
- Verify trivial class initialization and native layout, including nested POINT.
- Propagate User32.lib and Kernel32.lib through the Windows library dependency.
  The existing static target does not express these two native dependencies.

Expected x64 layout: WNDCLASSW size 72, alignment 8, field offsets
0, 8, 16, 20, 24, 32, 40, 48, 56, 64. MSG size 48, alignment 8,
field offsets 0, 8, 16, 24, 32, 36, 44. POINT size 8, alignment 4.
Verify against the installed SDK and generated LLVM IR before execution.

After compiler support and linking are available, build window_example or copy
main.cb into the application target. A window should appear and closing it
should cause WM_DESTROY, PostQuitMessage, and a zero exit status. GetMessageW
returns -1 on error, 0 on quit, and positive values for messages.

References:
- https://learn.microsoft.com/windows/win32/api/winuser/ns-winuser-wndclassw
- https://learn.microsoft.com/windows/win32/api/winuser/ns-winuser-msg
- https://learn.microsoft.com/windows/win32/winmsg/using-windows
- https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-getmessagew
