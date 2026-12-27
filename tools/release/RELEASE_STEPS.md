# How to get MaiCord.exe for Windows (0.9.2 with the Spotify fix)

Your `master` branch has the Spotify fix and version 0.9.2.
There are two ways to get `MaiCord.exe`.
Way 1 is the simple one: GitHub builds it for you, and you install nothing on your PC.
Way 2 makes an official GitHub Release page. It needs more steps.

## Way 1: Let GitHub build the zip (no install on your PC)

The `CI` workflow of this repo builds `MaiCord.exe` on a Windows machine.
It puts the program in a zip on the run page: `MaiCord.exe`, the `fonts` folder and the `licenses` folder.

1. Turn on workflows on your fork.
   Open https://github.com/twinighted/MaiCord/actions.
   Click the green button (**I understand my workflows, go ahead and enable them**).
2. Start the build by hand.
   Open https://github.com/twinighted/MaiCord/actions/workflows/ci.yml.
   On the right, click **Run workflow**. Keep the branch **master**.
   Click the green **Run workflow** button.
3. Refresh the page. A run named **CI** starts. Open it.
   Wait until the job **Client (Windows x64 Release)** has a green check mark.
   You do not need to wait for the other jobs to get the zip.
4. On the run page, find the **Artifacts** box at the bottom.
   Click the zip named `MaiCord-x64-...`.
   The name ends with the first 8 letters of the newest `master` commit (for example `MaiCord-x64-b728e4ad`).
   GitHub keeps the zip for 14 days.
5. Extract the zip. Keep `MaiCord.exe`, the `fonts` folder and the `licenses` folder together in one folder.
   Run `MaiCord.exe`.

Notes:
- This build is version 0.9.2 with the Spotify fix. It does not update itself (this fork has no release tags,
  so the build has no update identity). This is fine for normal use.
- Windows may show a blue warning (**SmartScreen**), because the program has no code signature.
  Click **More info**, then **Run anyway**.

## Way 2: Make a GitHub Release page (optional)

A GitHub Release is a page with files that anyone can download.
GitHub builds and signs it when you push a tag named `v0.9.2`.

1. Turn on workflows (Way 1, step 1).
2. Add two values that are already in `rules/client.txt` on `master`.
   Open https://github.com/twinighted/MaiCord/settings/variables/actions.
   Click **New repository variable** for each row:

   | Name | Value |
   | --- | --- |
   | `MAICORD_PLUGIN_CATALOG_PUBLIC_KEY` | `04997fc924ff9cf99c686663f870d003a5898559a319abffa57dd9816b62b94ed487c2cc013bd3ed30c2486a6fd4c5e38a2a30245079ec249b208cef276edc874a` |
   | `MAICORD_PLUGIN_CATALOG_NEXT_PUBLIC_KEY` | `0482c655b56792ca3193d742aa145e6f25093f771c0dc003ecaa763217ed25b2ecf22b1308d44e7b4dfe6b2fdd4e6831f589bfb9adda811e47c4e30b5c3a5885da` |

3. Make your own signing key one time on your Windows PC.
   This step needs Python 3.10 or newer only (no Visual Studio, no Git).

   - Install Python from https://www.python.org/downloads/.
     On the first page, tick **Add python.exe to PATH**.
   - Download the source code zip: https://github.com/twinighted/MaiCord/archive/refs/heads/master.zip.
     Extract it.
   - Open the extracted `MaiCord-master` folder. Click the address bar, type `powershell`, press Enter.
   - Run:
     ```
     python tools\release\generate_update_key.py "$env:USERPROFILE\maicord-update-key.jwk"
     ```
   - The tool prints 130 letters and digits. That is the public key.
     Add it as the repository variable `MAICORD_UPDATE_PUBLIC_KEY` (same variables page as step 2).
   - Run:
     ```
     notepad "$env:USERPROFILE\maicord-update-key.jwk"
     ```
     Copy all the text. Open https://github.com/twinighted/MaiCord/settings/secrets/actions.
     Click **New repository secret**. Name it `MAICORD_UPDATE_SIGNING_KEY`. Paste the text. Click **Add secret**.
     Keep an offline copy of the key, then delete the file.

4. Push two tags. This needs Git for Windows from https://git-scm.com/download/win.
   The release notes need the old tag `v0.9.1` too: it shows where the list of changes starts.
   In PowerShell, run:
   ```
   git clone https://github.com/twinighted/MaiCord.git
   cd MaiCord
   git tag v0.9.1 f79984feeb570c58677baae3b85adc25c3029f34
   git tag v0.9.2 origin/master
   git push origin v0.9.1 v0.9.2
   ```
   Open https://github.com/twinighted/MaiCord/actions. A run named **Release** starts.
   It builds and tests MaiCord on a Windows machine, then signs it. This can take some time.
   If the run fails, click the failed job and read the error. Fix the cause, push the fix to `master`,
   then push the tag again: `git push origin v0.9.2`.

5. Open https://github.com/twinighted/MaiCord/releases when the run passes.
   The release **MaiCord 0.9.2** is there.
   Under **Assets**, click `MaiCord-0.9.2-windows-x64.zip`.
   Extract it. The zip has a `MaiCord` folder with `MaiCord.exe`, `fonts` and `licenses`.
   Run `MaiCord.exe`.

## Build on your own PC (optional)

You need:
- Visual Studio Build Tools with the C++ desktop workload and the Windows SDK (this is not Visual Studio Code);
- Python 3.10 or newer, with **Add python.exe to PATH** ticked.

Then extract the source zip from Way 2, open PowerShell in the extracted folder and run:
```
tools\build.cmd
```
Run `..\MaiCord-build\Release\MaiCord.exe`. Keep the `fonts` and `licenses` folders in that same folder.

## Clean up two old test branches (optional)

Branches `twinighted-patch-1` and `twinighted-patch-2` came from an old guide that told you to paste workflow
text into `rules/build.txt`. That guide was wrong: a workflow must be a file in `.github/workflows`.
Those branches are not on `master` and you do not need them. Delete them at
https://github.com/twinighted/MaiCord/branches.

## Next release

For a later version:
1. Set the new number in `rules/build.txt` (`set project_version`) and add the notes in `.github/release-notes/vX.Y.Z.md`.
2. Push to `master`. Then push the new tag `vX.Y.Z` at `origin/master`:
   `git tag vX.Y.Z origin/master` then `git push origin vX.Y.Z`.
   GitHub then has the previous tag `v0.9.2`, so the notes list only the new changes.

The variables and the secret are needed one time only.
