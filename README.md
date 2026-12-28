<p align="center"><img src="logo.svg" width="128" alt="Claudinho logo"></p>

<h1 align="center">Claudinho</h1>

A tiny Claude for Windows 11 that shows up when a Claude Code session needs you (a permission, a question, a plan to approve) and goes away once you answer.

<p align="center"><img src="notification.gif" alt="A card saying Claude needs you, with the mascot in a Christmas hat"></p>

- **On the taskbar**: it sits next to your icons without covering anything. With no free room, it becomes a notification.
- **As a notification**: a card in the bottom right corner, with the project and the reason.

It is a single small C++ program with no dependencies. It never takes the focus, and it uses practically no CPU while hidden.

## Use

- **Click** it to open Claude on the session that has been waiting the longest. For a session in a terminal, it only opens the app.
- **Drag** it to another place on the taskbar.
- **Right-click** it, or use the tray icon, to dismiss it, change the mode or style, or start it with Windows.

Styles: classic, Christmas, party, Halloween, sunglasses, headphones, a photo of your choice, or automatic by date.

<p align="center"><img src="styles.png" alt="The six mascot styles"></p>

## Install

1. Download the zip from [Releases](https://github.com/vzsxytsxs/claudinho/releases/latest) and extract it to a folder of your choice. The exe isn't signed, so Windows may warn you the first time.
2. Merge `hooks.json` into `%USERPROFILE%\.claude\settings.json`, keeping any hooks you already have. Replace `C:/path/to/claudinho` with your folder.
3. Open `bin\claudinho.exe`.

The hook tells the program what happened and exits in about 10 ms. If Claudinho is closed, it exits right away, so Claude never waits. Nothing is sent over the network.

## Build

Install the Visual Studio Build Tools with C++ and run `build.cmd`. It creates `bin\claudinho.exe` and runs the self-test. When rebuilding, exit Claudinho first.

## Limits

- Questions written as plain text are recognized by simple rules, in English and Portuguese, which can be wrong.
- After you approve a slow tool that isn't a shell command, the mascot stays until the tool finishes.
- It only uses the main monitor.

Unofficial fan project, not affiliated with Anthropic.

## License

[MIT](LICENSE)
