# Continuous integration

[`.github/workflows/ci.yml`](../.github/workflows/ci.yml) runs three jobs.

| Job | Runs on | When | What it does |
| --- | --- | --- | --- |
| Host build and tests | GitHub-hosted Ubuntu | every push to `main`, every PR, `v*` tags | CMake build with `-Werror`, CTest, `make net-rebinder`, safety manifest |
| QNX 8.0 under QEMU | self-hosted runner labelled `qnx` | same, once the runner is set up | `tools/qnx-mac/setup.sh test`: qcc build, QNX image, boot in QEMU, run the suite |
| GitHub release | GitHub-hosted Ubuntu | `v*` tags only | publishes the QNX x86_64 binaries, the VM test summary and `safety_manifest.json` |

The QNX job is skipped until a runner is set up, so it never blocks a PR.

## Why the QNX job needs a self-hosted runner

The QNX SDP is licensed per myQNX account and is installed through QNX Software Center with that account's login. A GitHub-hosted runner starts empty each time, so it would need the SDP downloaded and the license activated on every run, with the myQNX password stored as a secret. A self-hosted runner on a machine where the SDP is already installed avoids that: the SDP and the credentials never leave that machine.

## Set up the runner

On the machine that will run the QNX tests:

1. Install the QNX tooling once and confirm it works as the user the runner will run as:

   ```sh
   tools/qnx-mac/setup.sh check   # must print "ready"
   ```

   See the comments at the top of [`tools/qnx-mac/setup.sh`](../tools/qnx-mac/setup.sh) for `image` and `install`.

2. In GitHub, open **Settings → Actions → Runners → New self-hosted runner**, pick the machine's OS and architecture, and run the download and `config.sh` commands it shows. When `config.sh` asks for extra labels, enter `qnx`. Run it from a shell where `docker` and `qemu-system-x86_64` are on `PATH`; the runner keeps that `PATH`.

3. Start it as a service so it survives logouts and restarts:

   ```sh
   ./svc.sh install
   ./svc.sh start
   ```

4. Turn the job on with a repository variable (**Settings → Secrets and variables → Actions → Variables**), or:

   ```sh
   gh variable set QNX_RUNNER --body true
   ```

Docker must be running on that machine whenever the job runs. If the runner is offline, QNX jobs wait in the queue until it comes back.

## Security

A self-hosted runner executes the workflow from whatever branch or PR triggered it. Anyone with write access to the repository can therefore run commands on the runner machine. Keep the repository private with only trusted collaborators, and don't run it under an account that holds other credentials you care about.

## Releases

Push a tag to publish a release:

```sh
git tag v0.1.0
git push origin v0.1.0
```

The release includes:

- `qpulse-qnx800-x86_64.tar.gz`: the qcc-built test and demo binaries that ran in the VM.
- `qnx-test-summary.txt`: the pass/fail summary from that run.
- `safety_manifest.json`

The QNX files are only included when the QNX job ran and passed. If it fails, no release is made. The QNX VM image isn't published, because it contains QNX's own binaries.

## Results

Each run's page shows the QNX pass/fail summary. The full per-test logs are kept for 14 days as the `qnx-test-logs` artifact.

### Public test report

After each QNX run on `main`, pass or fail, CI publishes a results page to https://qpulse-qnx-tests.vercel.app. The page shows each test's status and log, the IPC latency table, and the raw build and console logs. [`tools/ci/qnx_report.py`](../tools/ci/qnx_report.py) builds it from `build/qnx-mac/results`. It needs only Python 3, and you can also run it locally:

```sh
python3 tools/ci/qnx_report.py build/qnx-mac/results build/qnx-report
```

The page is public even though the repository is private. The deploy step is skipped until it has a Vercel token:

1. Create a token at https://vercel.com/account/tokens.
2. Save it as a repository secret: `gh secret set VERCEL_TOKEN`.

The repository variables `VERCEL_ORG_ID` and `VERCEL_PROJECT_ID` point the deploy at the `qpulse-qnx-tests` project. The runner machine also needs Node.js, because the deploy runs the Vercel CLI through `npx`. Timings from an emulated VM are not real-time evidence; pass/fail and priority-inheritance results are.
