# How to make a release that you can download

This guide makes release 0.9.2 of the Spotify fix on your fork, `twinighted/MaiCord`.
A GitHub release is a page with files that anyone can download.
GitHub builds the Windows file for you when a tag named `v0.9.2` is pushed.
A tag is a name for one commit.
The Spotify fix and the 0.9.2 version are already on your `master` branch.

You do **all** of the steps on the GitHub web pages in your browser.
You do not need Git, Python, a terminal, or any other program on your PC for steps 1, 3 and 4.
Step 2 makes the secret one time only, and it needs Python on your PC, or ask me to do it.

## 1. Turn on the release workflow

Your fork has GitHub's build jobs (workflows) off. They do nothing until you turn them on.

1. Open https://github.com/twinighted/MaiCord/actions.
2. Click the green button (**I understand my workflows, go ahead and enable them**).
3. Open https://github.com/twinighted/MaiCord/blob/master/.github/workflows/release.yml.
   Click **Enable workflow** if you see that button.

## 2. Make a signing key on GitHub

Every release is signed. You make the key with a GitHub build job, not on your PC.
You run the key tool in a temporary branch. Do not merge that branch.

1. Open https://github.com/twinighted/MaiCord.
   Make sure the branch list shows **master**.
2. Click `rules/build.txt`, then the pencil (**Edit this file**) button.
3. Add this line at the very end of the file, after a new empty line:
   ```
   # run-key
   ```
4. Click **Commit changes…**.
5. In the box, click **Create a new branch for this commit** and name it `key`.
   Click **Propose changes**, then **Create pull request**.
   GitHub shows the pull request "… from twinighted:key".
6. Open the **Files changed** tab.
   Beside `rules/build.txt`, click the **…** button, then **Edit file**.
   Do not use the pencil on the left here.
   The right-hand editor, with line numbers, is the file editor.
7. Click at the end of the empty line after `# run-key`. Paste all five lines below, then click **Commit changes…**:
   ```yaml
   name: Make a signing key
   on: push
   jobs:
     key:
       runs-on: windows-2025
       steps:
         - uses: actions/checkout@v4
         - run: python tools/release/generate_update_key.py "$env:RUNNER_TEMP\key.jwk"
   ```
8. Open https://github.com/twinighted/MaiCord/actions.
   Click the run named **Make a signing key**, then the job named **key**.
   Find the step named **Run python tools/release/generate_update_key.py …**.
   In its text, copy the line of 130 letters and digits after `MAICORD_UPDATE_PUBLIC_KEY`. That is the public key.
   The private key stays on GitHub's machine. You do not need it.
   To run it again, edit the file and add one empty line, then commit.
9. Open the pull request, scroll down, and click **Close pull request**, then **Delete branch**.

## 3. Add the variables on GitHub

Open https://github.com/twinighted/MaiCord/settings/variables/actions.
Click **New repository variable** for each row:

| Name | Value |
| --- | --- |
| `MAICORD_UPDATE_PUBLIC_KEY` | The public key (130 letters and digits) from step 2. |
| `MAICORD_PLUGIN_CATALOG_PUBLIC_KEY` | `04997fc924ff9cf99c686663f870d003a5898559a319abffa57dd9816b62b94ed487c2cc013bd3ed30c2486a6fd4c5e38a2a30245079ec249b208cef276edc874a` |
| `MAICORD_PLUGIN_CATALOG_NEXT_PUBLIC_KEY` | `0482c655b56792ca3193d742aa145e6f25093f771c0dc003ecaa763217ed25b2ecf22b1308d44e7b4dfe6b2fdd4e6831f589bfb9adda811e47c4e30b5c3a5885da` |

The last two values are the same as in `rules/client.txt` on `master`.

The build jobs also need a secret named `MAICORD_UPDATE_SIGNING_KEY`.
GitHub does not let a web page make it. Only the key tool can make it, on a Windows PC:

1. In the repo, click **Code**, then the green **Code** button, then **Download ZIP**.
   Extract the zip.
2. Install Python from https://www.python.org/downloads/. On the first page, tick **Add python.exe to PATH**.
3. Open the extracted `MaiCord-master` folder, click the address bar, type `powershell`, and press Enter.
4. Run:
   ```
   python tools\release\generate_update_key.py "$env:USERPROFILE\key.jwk"
   ```
5. Copy the new public key that it prints. Put it in the `MAICORD_UPDATE_PUBLIC_KEY` variable in place of the value from step 2.
6. Open `key.jwk` in Notepad (type `notepad $env:USERPROFILE\key.jwk`). Copy all its text.
   Open https://github.com/twinighted/MaiCord/settings/secrets/actions, click **New repository secret**,
   name it `MAICORD_UPDATE_SIGNING_KEY`, paste the text, and click **Add secret**.
   Keep a safe offline copy, then delete the file.

## 4. Make the tag `v0.9.2` on GitHub

The release notes need the old tag `v0.9.1` too. It shows where the list of changes starts.
No web page makes a tag. Ask me to make and push both tags for you.

When the tag is pushed, open https://github.com/twinighted/MaiCord/actions.
A run named **Release** starts. It builds and tests MaiCord on a Windows machine.
Wait for it. This can take some time.
No release is made when a test fails.

## 5. Download the release

1. Open https://github.com/twinighted/MaiCord/releases.
   The release **MaiCord 0.9.2** is there when the run passes.
2. Under **Assets**, click `MaiCord-0.9.2-windows-x64.zip`.
3. Extract the zip. Run `MaiCord.exe` in the `MaiCord` folder.

Your own Spotify activity now shows on your profile card in MaiCord.

## Next release

For a later version, do the same steps with the new number:

1. Set the new number in `rules/build.txt` (`set project_version`) and add the notes in `.github/release-notes/vX.Y.Z.md`.
   Do this on GitHub, or ask me. Use the real version number in place of `X.Y.Z`.
2. Push to `master`. Then push the new tag `vX.Y.Z` at `master`.
   GitHub then has the previous tag `v0.9.2`, so the notes list only the new changes.

The variables and the secret from step 3 are needed one time only.
