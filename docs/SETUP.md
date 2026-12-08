# Setup: Windows 11 laptop, no extra hardware

The host is **WSL2 Ubuntu 24.04** (native Ubuntu 22.04 or 24.04 works the same way). QNX documents QEMU images as supported on Ubuntu hosts. The target is **QNX OS 8.0 x86_64 in QEMU** with KVM acceleration. The toolchain is **QNX SDP 8.0 `qcc` (GCC 12)**.

Total time: about an hour, most of it the SDP download. **To see PitStop without installing anything,** open the project page: <https://pitstop-iota-sepia.vercel.app>. It has the video and a replay of the real dashboard, fed with telemetry recorded on QNX.

## 1. Free QNX licence (about 5 min, needs your login)

1. Create a myQNX account and request the free non-commercial licence at <https://qnx.software/en/developers/get-started/qnx-everywhere>.
2. Download **QNX Software Center for Linux hosts** (`qnx-setup-<version>-linux.run`) to your Windows Downloads folder.

## 2. WSL2 Ubuntu and the repository (about 10 min)

In PowerShell:

```powershell
wsl --install -d Ubuntu-24.04
```

Reboot if asked, open "Ubuntu 24.04", and create your Linux user. Then, inside Ubuntu:

```bash
cd /mnt/c && mkdir -p projects && cd projects
git clone https://github.com/Jyotirmoy-006/pitstop.git qnx && cd qnx
bash host/wsl/setup.sh        # make, qemu, socat, ssh key (~/.ssh/id_ed25519), KVM check
sudo apt-get install -y python3 python3-numpy    # host tools and the offline simulation checks
```

The repository can live anywhere. The scripts find their own paths. The examples here use `C:\projects\qnx`.

## 3. QNX SDP 8.0 (about 30 min)

**Headless**, in the terminal. The script prompts for your licence key and myQNX login, and stores neither:

```bash
bash host/wsl/install_sdp.sh  # finds qnx-setup-*-linux.run in your Windows Downloads folder
```

The script passes the myQNX password to QNX's command-line tool as an argument, so other users on the same machine could see it in the process list while it runs.

**Or with the GUI:** run the installer, open `~/qnx/qnxsoftwarecenter/qnxsoftwarecenter` (it opens through WSLg), sign in, choose **Add Installation**, then **QNX SDP 8.0** and install to `~/qnx800`. Then install the **Virtualization Drivers** package, which `mkqnximage --type=qemu` needs.

Check the install:

```bash
source ~/qnx800/qnxsdp-env.sh && qcc -V 2>&1 | head -3
```

## 4. Build, boot, run

```bash
host/wsl/pitstop.sh build     # qcc -> build/x86_64/*
host/wsl/pitstop.sh image     # mkqnximage --type=qemu --arch=x86_64 in ~/pitstop-vm
host/wsl/pitstop.sh up        # boots headless with KVM; ssh on 127.0.0.1:2222, dashboard on :8080
host/wsl/pitstop.sh deploy    # copies binaries, the dashboard and QNX's slm to /data/pitstop, starts it
```

`deploy` starts everything under **QNX SLM** (System Launch and Monitor), which restarts `plantd`, `pitstopd` and `telemd` if they die (`qnx/scripts/pitstop-slm.xml`). `telemd` runs with `-d`, demo mode, so the dashboard's fault-injection buttons work. Without `-d`, `kill`, `crash`, `safety`, `naive` and `load` are refused (see [`SECURITY.md`](SECURITY.md)).

Open <http://localhost:8080> in Windows. Use `host/wsl/pitstop.sh ssh` for a QNX shell, then:

```sh
cat /dev/pitstop
echo deploy balance_v2 > /dev/pitstop
```

## 5. AI pit crew (optional, about 10 min, 6.6 GB download)

Inside Ubuntu:

```bash
curl -fsSL https://ollama.com/install.sh | sh     # installs and starts the ollama service
ollama pull qwen2.5-coder:3b                      # fast model, ~2 GB, fits a 4 GB GPU
ollama pull qwen2.5-coder:7b                      # stronger model for the last attempt, ~4.7 GB
host/wsl/pitstop.sh crew                          # the pit crew takes goals from the dashboard
```

The dashboard's AI pit crew panel shows **offline** until `pitstop.sh crew` is running. Logs are in `~/pitcrew.log`. To use other models, run `PITCREW_MODEL=... PITCREW_STRONG_MODEL=... host/wsl/pitstop.sh crew`. `pitstop.sh all` runs steps 4 and 5 together, and skips the crew with a message if Ollama isn't installed.

## Keeping it running

WSL stops idle distros after 15 s, which also stops the QEMU VM. Add this to `%UserProfile%\.wslconfig` and run `wsl --shutdown` once:

```ini
[general]
instanceIdleTimeout=-1
[wsl2]
vmIdleTimeout=-1
```

Timing gets worse with VM uptime, and with anything heavy running on the laptop (games, video rendering). Reboot the VM (`pitstop.sh down && pitstop.sh up && pitstop.sh deploy`) before taking measurements.

## Checks

```bash
python3 host/smoke_test.py                 # 16 scenarios against the QNX target (~5 min)
host/wsl/evidence.sh                       # regenerates everything in docs/evidence/
```

## The project site (optional)

```bash
pip install markdown                        # renders docs/CODELAB.md
python site/build.py                        # site/dashboard, site/codelab, site/media
cd site && vercel deploy --prod             # needs a Vercel account
```
