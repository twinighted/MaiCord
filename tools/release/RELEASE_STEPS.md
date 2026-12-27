# How to make a release that you can download

This guide makes release 0.9.2 of the Spotify fix on your fork, `twinighted/MaiCord`.
A GitHub release is a page with files that anyone can download.
GitHub builds the Windows file for you when you push a tag named `v0.9.2`.
A tag is a name for one commit.
The Spotify fix and the 0.9.2 version are already on your `master` branch.
You do the steps below on the GitHub web pages and in one terminal window.

## 1. Turn on the release workflow

Your fork has GitHub's build jobs (workflows) off. They do nothing until you turn them on.

1. Open https://github.com/twinighted/MaiCord/actions.
2. Click the green button (**I understand my workflows, go ahead and enable them**).
3. Open https://github.com/twinighted/MaiCord/blob/master/.github/workflows/release.yml.
   Click **Enable workflow** if you see that button.

## 2. Make a signing key on your Windows PC

Every release is signed. Your PC makes the key. Keep the key private.

1. Open a terminal at a copy of your `master` branch.
   ```
   git clone https://github.com/twinighted/MaiCord.git
   cd MaiCord
   ```
2. Run the key tool:
   ```
   python tools\release\generate_update_key.py "%USERPROFILE%\maicord-update-key.jwk"
   ```
3. The tool prints a line of 130 letters and digits. That is the public key. Copy it.
4. Open `%USERPROFILE%\maicord-update-key.jwk` in a text editor. Copy all its text.
   Keep a safe offline copy, then delete the file.

## 3. Add the secret and the variables on GitHub

Open https://github.com/twinighted/MaiCord/settings/secrets/actions.

**Secret:** click **New repository secret**, then add:

| Name | Value |
| --- | --- |
| `MAICORD_UPDATE_SIGNING_KEY` | All the text of the `.jwk` file. |

**Variables:** click the **Variables** tab, then **New repository variable** for each row:

| Name | Value |
| --- | --- |
| `MAICORD_UPDATE_PUBLIC_KEY` | The public key (130 letters and digits) that the tool printed. |
| `MAICORD_PLUGIN_CATALOG_PUBLIC_KEY` | The value after `environment catalog_public_key` in `rules/client.txt`. |
| `MAICORD_PLUGIN_CATALOG_NEXT_PUBLIC_KEY` | The value after `environment catalog_next_public_key` in `rules/client.txt`. |

The last two values are already in the file `rules/client.txt` on `master`.

## 4. Push the two tags from the terminal

The release notes need the old tag `v0.9.1` too. It shows where the list of changes starts.

1. In the `MaiCord` folder from step 2, run:
   ```
   git fetch origin
   git tag v0.9.1 f79984feeb570c58677baae3b85adc25c3029f34
   git tag v0.9.2 origin/master
   git push origin v0.9.1 v0.9.2
   ```
2. Open https://github.com/twinighted/MaiCord/actions.
   A run named **Release** starts. It builds and tests MaiCord on a Windows machine.
   Wait for it. This can take some time.
3. If the run fails, click the failed job and read the error. Fix the cause, push the fix to `master`, then push the same tag again:
   `git push origin v0.9.2`. No release is made when a test fails.

## 5. Download the release

1. Open https://github.com/twinighted/MaiCord/releases.
   The release **MaiCord 0.9.2** is there when the run passes.
2. Under **Assets**, click `MaiCord-0.9.2-windows-x64.zip`.
3. Extract the zip. Run `MaiCord.exe` in the `MaiCord` folder.

Your own Spotify activity now shows on your profile card in MaiCord.

## If you only want the program now

You do not need a release to run the fix. Build it on your Windows PC:

1. In the `MaiCord` folder, run `tools\build.cmd`.
2. Run the program at `..\MaiCord-build\Release\MaiCord.exe`.

## Next release

For a later version, do the same steps with the new number:

1. Set the new number in `rules/build.txt` (`set project_version`).
2. Add the release notes in `.github/release-notes/vX.Y.Z.md`.
3. Commit and push to `master`. Use the real version number in place of `X.Y.Z`.
4. Make the tag for the new release, then push it: `git tag vX.Y.Z origin/master` then `git push origin vX.Y.Z`.
   GitHub then has the previous tag `v0.9.2`, so the notes list only the new changes.

The secret and the variables from step 3 are needed one time only.
