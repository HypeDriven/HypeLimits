# HypeLimits

HypeLimits is a dependency-free Windows 11 tray application for monitoring AI-provider allowances. It uses the Win32 API and Windows SDK only.

## Build

From a Visual Studio Developer Command Prompt:

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

The executable is produced as `build/hypelimits.exe`.

HypeLimits fetches session, weekly, and credit allowances from the same authorized endpoints the providers' own tools use. Connect with a subscription sign-in (OAuth or device-code) for Claude, Codex, Grok, Kimi Code, Antigravity, and Mistral to read plan usage; or paste an API key for prepaid credit; or reuse an official CLI login already on the PC. Mistral sign-in is Vibe's browser flow and returns an API key. That key, and a pasted Mistral key, both read the monthly Vibe Code and API allowances. There is no silent Mistral re-auth. With sync on, a Vibe install (Windows or WSL) that has no key yet gets the Mistral key HypeLimits holds. On first run you can opt in to keep those CLI tokens synced both ways with HypeLimits. **Disconnect** in Options (or unchecking **Show on the floating monitor and refresh this provider**) stops that provider's refresh and CLI sync and hides it from the floating window until you Connect again. After an official login, HypeLimits refreshes access tokens silently. If that fails, it retries CLI and cookie re-auth in the background with no login window. Click the orange row (or Connect) for a manual, visible sign-in. It does not scrape dashboards or invent usage values.

Antigravity in-app Google sign-in opens your browser (PKCE flow with a local `127.0.0.1` loopback redirect). HypeLimits reads the desktop OAuth client automatically from an installed Antigravity CLI (`agy`) binary on Windows or WSL, so no secret is compiled into HypeLimits and nothing needs to be pasted when `agy` is installed. If `agy` is not installed on the PC, you can optionally paste a Google OAuth client secret in **Options → Google Antigravity** (stored in Windows Credential Manager) as a fallback for Gemini CLI's public OAuth client.

## Multiple accounts

Use **Options → provider → Add account** to save another credential. Right-click the provider row in the floating widget (or click **Choose account**) to switch. The selected credential is written to supported Windows and discovered WSL CLI files, excluding unchecked WSL users. While it stays selected, a token refresh made by HypeLimits or by one CLI is passed on to the other CLI homes; a different login made in a CLI is left alone until you select the account again. Credentials remain in Windows Credential Manager.

Accounts show their username, email, or display name in the picker, Options, and multi-account monitor rows. Names are read from the saved login or provider profile; numbered labels are used only when no name is available.

Enable **Automatically rotate accounts when allowance runs out** on each provider tab to switch after polling confirms exhaustion. Depleted accounts are skipped until their reported reset; accounts without a reset time can be retried manually. Rotation stops when no eligible account remains.

DeepSeek has no supported CLI credential-file sync. Mistral selection writes `~/.vibe/.env` and the Windows keyring entry Vibe reads. Running clients may need to reload their credentials or restart before using a newly selected account.
