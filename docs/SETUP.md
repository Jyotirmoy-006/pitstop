# Setup: Windows 11 laptop, no extra hardware

The host is **WSL2 Ubuntu 24.04**. QNX documents QEMU images as supported on Ubuntu hosts. The target is **QNX OS 8.0 x86_64 in QEMU** with KVM acceleration. The toolchain is **QNX SDP 8.0 `qcc` (GCC)**.

## 1. Free QNX licence (about 5 min, needs your login)

1. Create a myQNX account and request the free non-commercial licence at <https://qnx.software/en/developers/get-started/qnx-everywhere>.
2. Download **QNX Software Center for Linux hosts** (`qnx-setup-<version>-linux.run`).

## 2. WSL2 Ubuntu (about 10 min)

In PowerShell:

```powershell
wsl --install -d Ubuntu-24.04
```

Reboot if asked, open "Ubuntu 24.04", and create your Linux user. Then, inside Ubuntu:

```bash
cd /mnt/c/projects/qnx
bash host/wsl/setup.sh        # qemu, socat, ssh key, KVM check
```

## 3. QNX SDP 8.0 (about 30 min)

Inside Ubuntu:

```bash
cp /mnt/c/Users/$USER_WIN/Downloads/qnx-setup-*-linux.run ~ && cd ~
chmod +x qnx-setup-*-linux.run && ./qnx-setup-*-linux.run
~/qnx/qnxsoftwarecenter/qnxsoftwarecenter     # GUI opens through WSLg
```

In QNX Software Center:

1. Sign in.
2. Choose **Add Installation**, then **QNX SDP 8.0**, and install to `~/qnx800`.
3. Search for and install the **Virtualization Drivers** package. `mkqnximage --type=qemu --arch=x86_64` requires it.

Check the install:

```bash
source ~/qnx800/qnxsdp-env.sh && qcc -V 2>&1 | head -3
```

## 4. Build, boot, run

```bash
cd /mnt/c/projects/qnx
host/wsl/pitstop.sh build     # qcc -> build/x86_64/*
host/wsl/pitstop.sh image     # mkqnximage --type=qemu --arch=x86_64 in ~/pitstop-vm
host/wsl/pitstop.sh up        # boots headless; forwards :8080 to the QNX target
host/wsl/pitstop.sh deploy    # scp to /data/pitstop and start the demo
```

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
host/wsl/pitstop.sh crew                          # pit crew takes goals from the dashboard
```

The dashboard's AI pit crew panel shows **offline** until `pitstop.sh crew` is running. Logs are in `~/pitcrew.log`. To use other models: `PITCREW_MODEL=... PITCREW_STRONG_MODEL=... host/wsl/pitstop.sh crew`.

## Keeping it running

WSL stops idle distros after 15 s, which also stops the QEMU VM. Add this to `%UserProfile%\.wslconfig` and run `wsl --shutdown` once:

```ini
[general]
instanceIdleTimeout=-1
[wsl2]
vmIdleTimeout=-1
```

## Checks

Run the end-to-end check from Windows or WSL:

```bash
python3 host/smoke_test.py http://localhost:8080
```
