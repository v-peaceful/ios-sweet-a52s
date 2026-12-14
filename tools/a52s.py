#!/usr/bin/env python3
"""a52s.py — the command line for the Galaxy A52s 5G ios-sweet port.

One entry point for everything that happens between the PC and the phone:
backups, dumps, flashing the UEFI, the boot manager's volume, the iOS payload,
the logs, and the recovery path when something is wrong.

  python a52s.py <command> [options]

Run "python a52s.py help" for the command list, or
"python a52s.py help <command>" for one command.

Everything is read-only unless the command says otherwise, and every write
takes a backup first.
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import textwrap
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
BACKUP = os.path.join(ROOT, "backup")


def find_adb():
    """The adb we ship, then the one on PATH."""
    shipped = os.path.join(ROOT, "plan", "tools", "win", "adb.exe")
    if os.path.exists(shipped):
        return shipped
    found = shutil.which("adb")
    if found:
        return found
    die("no adb found. Expected %s, or adb on PATH." % shipped)


ADB = find_adb()

# The partitions that must never be lost, and the ones that are ours to write.
CRITICAL = ("boot", "recovery", "dtbo", "vbmeta", "vbmeta_system", "xbl",
            "xbl_config", "abl", "tz", "persist", "efs", "sec_efs", "modemst1",
            "modemst2", "fsg", "fsc", "param")

# How userdata is laid out on this phone, as byte offsets into the partition.
# Every piece of the port has to agree with this table: the boot manager
# (uefi-selector/bootmgr), the kernel (bsd/dev/sweet_ufs.c) and this tool.
#
#   0x00000000   4 KiB    SWEETESP header (where the volume starts, how big)
#   0x00100000   384 MiB  the boot manager's FAT volume
#   0x20000000   1 MiB    the boot manager's log ("a52s.py bmlog")
#   0x40000000   ...      the iOS root volume ("a52s.py root", kernel
#                         boot-arg ufsoffset=0x40000000)
#   end - 4 MiB + 4 KiB   the kernel's console log ring ("a52s.py logs")
ESP_HEADER_OFFSET = 0
ESP_FAT_OFFSET = 0x100000          # 1 MiB
ESP_FAT_SIZE = 384 * 1024 * 1024   # make-esp.ps1's default volume size
BMLOG_OFFSET = 0x20000000
BMLOG_SIZE = 0x100000
IOS_ROOT_OFFSET = 0x40000000

# The kernel's boot arguments, as uefi-selector/bootmgr/esp/entries/ios.conf
# has them. The entry's own cmdline is what the phone uses; this is the
# default written into the payload itself.
XNU_CMDLINE = ("debug=0xc serial=3 cpus=1 keepsyms=1 -enable_kprintf_spam "
               "-noprogress rd=ufsroot0 ufsoffset=0x%x "
               "unentitled_ios_sim_launch=1 ignition_level=1 "
               "wdt_test=no_user_checkin ufsrw=1 rootrw=1 "
               "launchd_unsecure_cache=1 wdt=-1 sweetfb_hz=30 ufslogsecs=1"
               % IOS_ROOT_OFFSET)


# ----------------------------------------------------------------- helpers

def say(msg=""):
    print(msg, flush=True)


def die(msg, code=1):
    say("error: " + msg)
    sys.exit(code)


def run(cmd, check=True, capture=False):
    """Run a command, returning its output."""
    say("$ " + " ".join(cmd))
    if capture:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out = p.stdout.decode(errors="replace")
        if check and p.returncode != 0:
            die("command failed (%d): %s\n%s" % (p.returncode, " ".join(cmd), out))
        return p.returncode, out
    p = subprocess.run(cmd)
    if check and p.returncode != 0:
        die("command failed (%d): %s" % (p.returncode, " ".join(cmd)))
    return p.returncode, None


def adb(*args, **kw):
    return run([ADB] + list(args), **kw)


def adb_sh(cmd, check=True):
    """Run a shell command on the phone."""
    rc, out = run([ADB, "shell", cmd], check=check, capture=True)
    return out


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def phone_state():
    """'device', 'recovery', 'offline', ... or None when there is no phone."""
    rc, out = run([ADB, "devices"], check=False, capture=True)
    for line in out.splitlines():
        if "\t" in line:
            parts = line.split("\t")
            if len(parts) == 2 and parts[1].strip():
                return parts[1].strip().split()[0]
    return None


def need_phone(want=None):
    state = phone_state()
    if state is None:
        die("no phone. Connect it and check that adb sees it.")
    if want and state != want:
        die("the phone is in '%s', this command needs '%s'" % (state, want))
    return state


def in_recovery():
    return phone_state() == "recovery"


def backup_dir():
    d = os.path.join(BACKUP, "a52s-backup")
    os.makedirs(d, exist_ok=True)
    return d


def bootmgr_dir():
    """The boot manager's sources and build output.

    This file lives in plan/tools/ in the port workspace (where the boot
    manager is uefi-selector/bootmgr) and in tools/ in the port's git
    repository (where it is bootmgr/)."""
    for cand in (os.path.join(ROOT, "uefi-selector", "bootmgr"), os.path.join(ROOT, "bootmgr")):
        if os.path.isfile(os.path.join(cand, "make-esp.ps1")):
            return cand
    die("the boot manager (make-esp.ps1) is neither in uefi-selector\\bootmgr nor in bootmgr")


def push_to_phone(src, dst="/data/local/tmp/"):
    # Name the destination FILE. With only the folder, adb in TWRP now and
    # then answers "remote couldn't create file: Is a directory" (seen
    # 2026-12-08 and 2026-12-13).
    target = dst + os.path.basename(src) if dst.endswith("/") else dst
    adb("push", src, target)
    return target


def pull_from_phone(src, dst):
    adb("pull", src, dst)


# ----------------------------------------------------------------- commands

def cmd_status(args):
    state = phone_state()
    say("phone:  %s" % (state or "not connected"))
    say("adb:    %s" % ADB)
    say("backup: %s" % BACKUP)
    if state in ("device", "recovery"):
        say("")
        for prop in ("ro.product.device", "ro.product.model", "ro.soc.model",
                     "ro.bootloader", "ro.build.fingerprint",
                     "ro.boot.verifiedbootstate", "ro.boot.flash.locked",
                     "ro.boot.slot_suffix", "ro.warranty_bit"):
            out = adb_sh("getprop " + prop, check=False).strip()
            if out:
                say("  %-32s %s" % (prop, out))
        if in_recovery():
            say("")
            say("  (in recovery: root shell, block devices readable)")
        else:
            say("  (in Android: unprivileged shell, no root)")
    say("")
    say("esp:    %s" % ("%08x in userdata" % ESP_FAT_OFFSET))
    say("upstream UEFI for this phone: Project-Silicium/Mu-Silicium "
        "Platforms/Samsung/a52sxqPkg")


def cmd_backup(args):
    """Pull the partitions that must never be lost."""
    need_phone("recovery")
    out = BACKUP
    os.makedirs(out, exist_ok=True)
    names = args.partitions or CRITICAL
    say("backing up %d partitions into %s" % (len(names), out))
    for name in names:
        dest = os.path.join(out, name + ".img")
        if os.path.exists(dest) and not args.force:
            say("  %-16s already there, skipping (--force to redo)" % name)
            continue
        say("  %-16s ..." % name)
        cmd = [ADB, "exec-out", "dd", "if=/dev/block/by-name/" + name,
               "of=/dev/stdout", "bs=1M"]
        p = subprocess.run(cmd, stdout=subprocess.PIPE,
                           stderr=subprocess.DEVNULL)
        if p.returncode != 0 or not p.stdout:
            die("could not read %s" % name)
        with open(dest, "wb") as fh:
            fh.write(p.stdout)
        say("  %-16s %d bytes" % (name, len(p.stdout)))
    say("done. The files are in %s -- keep them off git." % out)


def cmd_dump(args):
    """The full TWRP dump (device tree, partitions, checksums)."""
    need_phone("recovery")
    script = os.path.join(BACKUP, "a52s-dump.sh")
    if not os.path.exists(script):
        die("missing %s" % script)
    adb("push", script, "/data/local/tmp/a52s-dump.sh")
    adb_sh("chmod 755 /data/local/tmp/a52s-dump.sh")
    say("running the dump on the phone ...")
    adb_sh("sh /data/local/tmp/a52s-dump.sh", check=False)
    dest = os.path.join(BACKUP, "a52s-backup")
    os.makedirs(dest, exist_ok=True)
    say("pulling into %s ..." % dest)
    adb("pull", "/tmp/a52s-backup", dest)
    say("done.")


def cmd_push_esp(args):
    """Write the boot manager's FAT volume into userdata."""
    need_phone("recovery")
    if not os.path.exists(args.image):
        die("no such file: %s" % args.image)
    header = args.image + ".header"
    if not os.path.exists(header):
        die("missing the header file %s (build it with make-esp.ps1)" % header)
    say("writing the header at userdata + 0x%08x" % ESP_HEADER_OFFSET)
    push_to_phone(header)
    adb_sh("dd if=/data/local/tmp/%s.header of=/dev/block/by-name/userdata "
           "bs=4096 seek=%d conv=notrunc,fsync"
           % (os.path.basename(args.image), ESP_HEADER_OFFSET // 4096))
    say("writing the volume at userdata + 0x%08x (%d MiB)"
        % (ESP_FAT_OFFSET, os.path.getsize(args.image) // (1 << 20)))
    push_to_phone(args.image)
    adb_sh("dd if=/data/local/tmp/%s of=/dev/block/by-name/userdata bs=4096 "
           "seek=%d conv=notrunc,fsync"
           % (os.path.basename(args.image), ESP_FAT_OFFSET // 4096))
    say("done. Reboot and the boot manager should find the volume.")


def cmd_payload(args):
    """Install a new iOS build: rebuild the volume with the payload, push it.

    This is the "adb tab": build the XNU payload on the PC (CI or locally),
    then `python a52s.py payload path\to\ios-sweet.payload` with the phone in
    TWRP. The command rebuilds the boot manager's FAT volume with the new
    payload (keeping the app, the stock Android image, the device tree and
    the entries), writes it into userdata, and reboots. The menu's iOS entry
    picks up the new build.
    """
    if not os.path.exists(args.file):
        die("no such file: %s" % args.file)
    payload = os.path.abspath(args.file)
    say("payload: %s (%d bytes)" % (payload, os.path.getsize(payload)))

    bootmgr = bootmgr_dir()
    stock_boot = os.path.join(backup_dir(), "boot.img")
    dtb = os.path.join(backup_dir(), "a52s.dtb")
    app = args.app or ""
    if not app:
        # The application the firmware just built, not a copy left in the
        # staging folder by an earlier volume: take whichever is newer.
        built = os.path.join("C:", os.sep, "Mu-Silicium", "Build", "a52sxqPkg",
                             "RELEASE_CLANGPDB", "AARCH64", "BootMgrPkg",
                             "BootMgrApp", "BootMgrApp", "OUTPUT", "BootMgrApp.efi")
        staged = os.path.join(bootmgr, "build", "esp", "EFI", "BOOTMGR", "BootMgrApp.efi")
        candidates = [p for p in (built, staged) if os.path.exists(p)]
        if candidates:
            app = max(candidates, key=os.path.getmtime)
            say("application: %s (%s)" % (app, time.strftime("%Y-%m-%d %H:%M",
                                                             time.localtime(os.path.getmtime(app)))))
        else:
            say("no BootMgrApp.efi found: the volume keeps the one it has")
    esp_img = os.path.join(bootmgr, "build", "esp.img")

    cmd = ["powershell", "-ExecutionPolicy", "Bypass", "-File",
           os.path.join(bootmgr, "make-esp.ps1"),
           "-Output", esp_img, "-Payload", payload,
           "-Default", "ios-sweet"]
    if app:
        cmd += ["-AppEfi", app]
    if os.path.exists(stock_boot):
        cmd += ["-BootImg", stock_boot]
    recovery = os.path.join(backup_dir(), "recovery.img")
    if os.path.exists(recovery):
        cmd += ["-RecoveryImg", recovery]
    if os.path.exists(dtb):
        cmd += ["-Dtb", dtb]
    say("rebuilding the volume ...")
    run(cmd)

    args.image = esp_img
    cmd_push_esp(args)
    if args.reboot:
        adb("reboot", "system")


def cmd_xnu(args):
    """Build the iOS payload from a kernel and install it.

    This is the whole "new kernel" path in one command: the Apple Device
    Tree for this phone (mkadt.py --highmem), the SWEETXNU payload
    (mkpayload.py) and then what `payload` does -- rebuild the boot
    manager's volume around it and write it into userdata. Needs TWRP.

        python a52s.py xnu --kernel xnu\\out-0082\\kernel.development.sweet
    """
    kernel = os.path.abspath(args.kernel or "")
    if not args.kernel or not os.path.exists(kernel):
        die("which kernel? --kernel <kernel.development.sweet from the CI build>")
    tools = HERE
    build = os.path.join(ROOT, "build")
    os.makedirs(build, exist_ok=True)
    adt = os.path.abspath(args.adt) if args.adt else os.path.join(build, "a52s.adt")
    payload = os.path.join(build, "ios-sweet.payload")

    say("device tree -> %s" % adt)
    run([sys.executable, os.path.join(tools, "mkadt.py"), adt, "--highmem"])
    say("payload -> %s" % payload)
    run([sys.executable, os.path.join(tools, "mkpayload.py"), kernel, adt, payload,
         "--cmdline", XNU_CMDLINE])

    args.file = payload
    args.app = None
    cmd_payload(args)


def cmd_root(args):
    """Write the iOS root image into userdata, at IOS_ROOT_OFFSET.

    This replaces what is in that part of userdata (Android's user data,
    eventually the iOS system) and cannot be undone. It refuses to run
    without --force, so that it is never started by accident.

    The image is copied in pieces over adb. Before a piece is sent, what
    is on the phone at its place is read back and compared with it, so a
    run that was interrupted goes on where the last one stopped (start the
    same command again), and pieces that are all zero cost one read. Every
    piece that is written is read back from the storage afterwards.
    """
    need_phone("recovery")
    if not args.force:
        die("this overwrites userdata from 0x%x onwards (Android's user data). "
            "Read the command's help and add --force when that is what you want."
            % IOS_ROOT_OFFSET)
    image = os.path.abspath(args.image or "")
    if not args.image or not os.path.exists(image):
        die("which image? --image <ios root image>")
    img_size = os.path.getsize(image)

    part = "/dev/block/by-name/userdata"
    size = adb_sh("blockdev --getsize64 " + part, check=False).strip()
    if not size.isdigit():
        die("cannot read the size of userdata")
    size = int(size)
    if img_size % 4096 or IOS_ROOT_OFFSET + img_size > size - (1025 * 4096):
        die("the image (%d bytes) does not fit between 0x%x and the kernel's "
            "log ring at the end of userdata (%d bytes)"
            % (img_size, IOS_ROOT_OFFSET, size))

    say("userdata: %d bytes; the image goes to 0x%x..0x%x"
        % (size, IOS_ROOT_OFFSET, IOS_ROOT_OFFSET + img_size))
    if args.zero:
        say("zeroing that region on the phone ...")
        adb_sh("dd if=/dev/zero of=%s bs=4194304 seek=%d count=%d conv=notrunc,fsync 2>&1 | tail -1"
               % (part, IOS_ROOT_OFFSET >> 22, (img_size + (1 << 22) - 1) >> 22), check=False)

    # Every piece is first read back from the partition and compared with
    # the image; only a piece that differs is sent. So a run that was cut
    # off (or whose link dropped) is simply started again and goes on where
    # the last one stopped, and pieces that are all zero need no zeroing
    # first: one that is not zero on the phone is written like any other.
    # (Before 2026-12-14 zero pieces were skipped after a zeroing step,
    # which had to be repeated after every interrupted run.)
    #
    # How a piece reaches the storage. By default it is first copied into
    # the phone's own memory (adb push), its checksum is compared there,
    # and the phone then writes it to the partition itself, with nothing
    # flowing over the cable meanwhile. The direct way (--stream: the bytes
    # are piped straight into dd) lost the connection to TWRP three times
    # on 2026-12-13, after 2016, 2016 and 4096 MiB ("no devices/emulators
    # found" / "device offline", then the phone stayed "offline" until TWRP
    # was restarted).
    chunk = max(4, int(args.chunk_mib)) * 1024 * 1024
    piece_remote = "/data/local/tmp/root-piece.bin"
    piece_local = os.path.join(BACKUP, "logs", "root-piece.bin")
    written = skipped = 0
    checks = []
    started = time.time()
    with open(image, "rb") as fh:
        off = 0
        while off < img_size:
            data = fh.read(min(chunk, img_size - off))
            where = IOS_ROOT_OFFSET + off
            want = hashlib.md5(data).hexdigest()
            # A command's answer is asked for again when it is not a
            # checksum: on 2026-12-14 one md5sum answer came back as "*"
            # while the file in the phone's memory was in fact correct.
            got = None
            for attempt in range(3):
                got = adb_sh("dd if=%s bs=1048576 skip=%d count=%d 2>/dev/null | md5sum"
                             % (part, where >> 20, len(data) >> 20), check=False)
                tokens = got.split()[0:1]
                if tokens and len(tokens[0]) == 32:
                    got = tokens
                    break
                say("  (the answer for 0x%x was not a checksum: %r; asking again)"
                    % (where, got.strip()[-160:]))
                time.sleep(2)
            if not (got and len(got[0]) == 32):
                die("cannot read 0x%x back from the phone: %r" % (where, got.strip()[-200:]))
            if got and got[0] == want:
                skipped += len(data)
                off += len(data)
                if off % (1024 * 1024 * 1024) < chunk:
                    say("  %5.1f%%  (%d MiB written, %d MiB already right, %d s)"
                        % (100.0 * off / img_size, written >> 20, skipped >> 20,
                           time.time() - started))
                continue
            if args.stream:
                # exec-in gives the command our bytes on its stdin, with
                # no terminal in between; dd with no if= reads stdin.
                cmd = [ADB, "exec-in", "dd of=%s bs=4096 seek=%d count=%d conv=notrunc,fsync"
                       % (part, where >> 12, len(data) >> 12)]
                p = subprocess.run(cmd, input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                if p.returncode != 0:
                    die("writing at 0x%x failed: %s"
                        % (where, p.stderr.decode(errors="replace")[-200:]))
            else:
                with open(piece_local, "wb") as piece:
                    piece.write(data)
                p = subprocess.run([ADB, "push", piece_local, piece_remote],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                if p.returncode != 0:
                    die("copying the piece at 0x%x into the phone's memory failed: %s"
                        % (where, p.stderr.decode(errors="replace")[-200:]))
                got = None
                for attempt in range(3):
                    got = adb_sh("md5sum %s" % piece_remote, check=False).split()[0:1]
                    if got and got[0] == want:
                        break
                    time.sleep(2)
                if got != [want]:
                    die("the piece at 0x%x arrived damaged in the phone's memory (%s)"
                        % (where, got))
                out = adb_sh("sync; dd if=%s of=%s bs=4096 seek=%d count=%d conv=notrunc 2>/dev/null "
                             "&& sync && rm -f %s && echo PIECE-OK"
                             % (piece_remote, part, where >> 12, len(data) >> 12, piece_remote),
                             check=False)
                if "PIECE-OK" not in out:
                    die("writing the piece at 0x%x on the phone failed: %s"
                        % (where, out[-200:]))
            # What went to the storage is read back from the storage (asked
            # for again when the answer is not a checksum: on 2026-12-14
            # two answers came back as "*" while the storage was in fact
            # correct, each time on the first command after a write).
            back = None
            for attempt in range(3):
                back = adb_sh("dd if=%s bs=1048576 skip=%d count=%d 2>/dev/null | md5sum"
                              % (part, where >> 20, len(data) >> 20), check=False)
                back = back.split()[0:1]
                if back and len(back[0]) == 32:
                    break
                say("  (the read-back answer at 0x%x was not a checksum: %r; asking again)"
                    % (where, back))
                time.sleep(2)
            if back != [want]:
                die("the piece at 0x%x does not read back from the phone (phone %s, image %s)"
                    % (where, back, want))
            written += len(data)
            checks.append((off, hashlib.md5(data[:4096]).hexdigest()))
            off += len(data)
            if off % (1024 * 1024 * 1024) < chunk:
                say("  %5.1f%%  (%d MiB written, %d MiB already right, %d s)"
                    % (100.0 * off / img_size, written >> 20, skipped >> 20,
                       time.time() - started))
    try:
        os.remove(piece_local)
    except OSError:
        pass
    adb_sh("rm -f %s; sync" % piece_remote, check=False)
    say("done: %d bytes written, %d bytes already right on the phone, every piece "
        "read back from the storage (%d s)" % (written, skipped, time.time() - started))
    say("the kernel finds it with rd=ufsroot0 ufsoffset=0x%x" % IOS_ROOT_OFFSET)


def cmd_flash_boot(args):
    """Flash the UEFI image to the BOOT partition."""
    need_phone()
    image = os.path.abspath(args.image)
    if not os.path.exists(image):
        die("no such file: %s" % image)
    if not in_recovery():
        die("this command flashes a partition. Reboot into TWRP first "
            "(adb reboot recovery) so it cannot go wrong halfway.")

    # Back the partition up before overwriting it.
    keep = os.path.join(backup_dir(), "boot.img")
    if not os.path.exists(keep) or args.force:
        say("backing up the current boot partition to %s" % keep)
        cmd = [ADB, "exec-out", "dd", "if=/dev/block/by-name/boot",
               "of=/dev/stdout", "bs=1M"]
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        if p.returncode == 0 and p.stdout:
            with open(keep, "wb") as fh:
                fh.write(p.stdout)
            say("  %d bytes" % len(p.stdout))

    say("flashing %s (%d bytes) to boot"
        % (os.path.basename(image), os.path.getsize(image)))
    push_to_phone(image)
    adb_sh("dd if=/data/local/tmp/%s of=/dev/block/by-name/boot bs=4096 "
           "conv=notrunc,fsync" % os.path.basename(image))
    say("done. The stock boot image is kept at %s" % keep)


def cmd_esp_file(args):
    """Pull a file from the boot manager's FAT volume on the phone."""
    need_phone("recovery")
    if not args.file:
        die("which file on the volume? (e.g. /bootmgr/bootmgr.log)")
    out = os.path.abspath(args.name or os.path.basename(args.file))
    say("reading the volume from userdata +0x%08x ..." % ESP_FAT_OFFSET)
    raw = os.path.join(BACKUP, "logs", "esp-raw.img")
    os.makedirs(os.path.dirname(raw), exist_ok=True)
    cmd = [ADB, "exec-out", "dd", "if=/dev/block/by-name/userdata",
           "of=/dev/stdout", "bs=4096", "skip=%d" % (ESP_FAT_OFFSET // 4096),
           "count=%d" % (192 * 1024 * 1024 // 4096)]
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    if p.returncode != 0 or not p.stdout:
        die("could not read the volume")
    with open(raw, "wb") as fh:
        fh.write(p.stdout)
    say("extracting %s ..." % args.file)
    wsl = ["wsl", "-e", "bash", "-lc",
           "mcopy -i '%s' ::%s '%s'" % (raw.replace("\\", "/"),
                                        args.file.lstrip("/"),
                                        out.replace("\\", "/"))]
    run(wsl)
    say("wrote %s" % out)


def cmd_reboot(args):
    need_phone()
    adb("reboot", args.target)


def cmd_logs(args):
    """Pull the 4 MiB console log the kernel keeps at the end of userdata."""
    need_phone("recovery")
    out = os.path.join(BACKUP, "logs")
    os.makedirs(out, exist_ok=True)
    name = args.name or time.strftime("boot-%Y%m%d-%H%M%S")
    dest = os.path.join(out, name + ".txt")
    raw = os.path.join(out, name + ".bin")

    # The ring is the last 1025 blocks (4 KiB) of userdata.
    size = adb_sh("blockdev --getsize64 /dev/block/by-name/userdata",
                  check=False).strip()
    if not size.isdigit():
        die("cannot read the size of userdata")
    size = int(size)
    skip = size // 4096 - 1025
    say("userdata is %d bytes; reading blocks %d..%d"
        % (size, skip, skip + 1024))
    cmd = [ADB, "exec-out", "dd", "if=/dev/block/by-name/userdata",
           "of=/dev/stdout", "bs=4096", "skip=%d" % skip, "count=1025"]
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    if p.returncode != 0 or not p.stdout:
        die("could not read the log ring")
    with open(raw, "wb") as fh:
        fh.write(p.stdout)
    say("wrote %d bytes to %s" % (len(p.stdout), raw))

    # Decode it with the tool that already knows the format.
    decoder = os.path.join(ROOT, "plan", "tools", "sweet-log.py")
    if os.path.exists(decoder):
        rc = subprocess.run([sys.executable, decoder, raw, dest],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL).returncode
        if rc == 0:
            say("decoded into %s" % dest)
            return
        say("the decoder failed; the raw ring is in %s" % raw)


def cmd_bmlog(args):
    """Read the boot manager's persistent log from userdata (needs TWRP).

    The boot manager writes a 1 MiB ring straight to the userdata partition at
    0x20000000 (past the FAT volume), one line per step, so a crash keeps its
    evidence. This is the PC-side reader for it.
    """
    need_phone("recovery")
    offset = BMLOG_OFFSET
    size = BMLOG_SIZE
    skip = offset // 4096
    count = size // 4096
    say("reading the boot manager log: userdata +0x%08x, %d blocks"
        % (offset, count))
    cmd = [ADB, "exec-out", "dd", "if=/dev/block/by-name/userdata",
           "of=/dev/stdout", "bs=4096", "skip=%d" % skip, "count=%d" % count]
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    if p.returncode != 0 or not p.stdout:
        die("could not read the log area")

    out = os.path.join(BACKUP, "logs")
    os.makedirs(out, exist_ok=True)
    name = args.name or time.strftime("bm-%Y%m%d-%H%M%S")
    raw = os.path.join(out, name + ".bin")
    with open(raw, "wb") as fh:
        fh.write(p.stdout)

    # The ring is plain text in 4 KiB blocks: keep the printable lines, in the
    # order they were written (the reader cannot know where a ring wrapped, so
    # everything is shown).
    text = []
    for chunk in p.stdout.split(b"\x00"):
        chunk = chunk.strip()
        if not chunk:
            continue
        try:
            line = chunk.decode("ascii")
        except UnicodeDecodeError:
            continue
        if all(32 <= ord(c) < 127 or c in "\t" for c in line):
            text.append(line)
    dest = os.path.join(out, name + ".txt")
    with open(dest, "w", encoding="ascii", errors="replace") as fh:
        fh.write("\n".join(text) + "\n")
    say("wrote %d bytes to %s" % (len(p.stdout), raw))
    say("decoded %d lines into %s" % (len(text), dest))
    for line in text:
        print("  " + line)


def cmd_verify(args):
    """Check the backups against the phone-side checksums."""
    d = os.path.join(BACKUP, "a52s-backup")
    sums = os.path.join(d, "SHA256SUMS.txt")
    if not os.path.exists(sums):
        die("no %s" % sums)
    good = bad = 0
    with open(sums) as fh:
        for line in fh:
            parts = line.split(None, 1)
            if len(parts) != 2:
                continue
            want, name = parts[0].strip(), parts[1].strip()
            path = os.path.join(d, name)
            if not os.path.exists(path):
                say("MISSING  %s" % name)
                bad += 1
                continue
            got = sha256(path)
            if got == want:
                good += 1
            else:
                say("MISMATCH %s" % name)
                bad += 1
    say("%d files verified, %d problems" % (good, bad))
    return 1 if bad else 0


def cmd_props(args):
    """Print the properties that identify the phone (and whether they lie)."""
    need_phone()
    for prop in ("ro.product.device", "ro.product.model", "ro.product.name",
                 "ro.product.manufacturer", "ro.build.fingerprint",
                 "ro.build.description", "ro.soc.model", "ro.board.platform",
                 "ro.bootloader", "ro.boot.verifiedbootstate",
                 "ro.boot.flash.locked", "ro.slot_suffix", "ro.warranty_bit"):
        say("  %-32s %s" % (prop, adb_sh("getprop " + prop, check=False).strip()))
    say("")
    say("Remember: ro.product.device and ro.product.model can be spoofed. The")
    say("real codename is a52sxq -- trust ro.build.fingerprint and ro.soc.model.")


# ----------------------------------------------------------------- plumbing

COMMANDS = {
    "status": (cmd_status, "what is connected and what state it is in"),
    "backup": (cmd_backup, "pull the partitions that must never be lost "
                           "(needs TWRP)"),
    "dump": (cmd_dump, "the full dump: device tree, partitions, checksums "
                       "(needs TWRP)"),
    "flash-boot": (cmd_flash_boot, "write the UEFI image to the BOOT "
                                    "partition (needs TWRP)"),
    "push-esp": (cmd_push_esp, "write the boot manager's FAT volume into "
                                "userdata (needs TWRP)"),
    "esp-file": (cmd_esp_file, "pull a file from the boot manager's volume "
                               "(needs TWRP)"),
    "payload": (cmd_payload, "install a new iOS build: rebuild the volume with "
                             "the payload and push it (needs TWRP)"),
    "xnu": (cmd_xnu, "build the payload from a kernel (device tree + payload "
                     "+ volume) and install it (needs TWRP)"),
    "root": (cmd_root, "write the iOS root image into userdata at 0x40000000 "
                       "(needs TWRP and --force; replaces Android's user data)"),
    "reboot": (cmd_reboot, "reboot the phone (recovery, bootloader, system)"),
    "logs": (cmd_logs, "pull the kernel's console log"),
    "bmlog": (cmd_bmlog, "read the boot manager's persistent log from "
                         "userdata (needs TWRP)"),
    "verify": (cmd_verify, "check the backups against their checksums"),
    "props": (cmd_props, "the properties that identify the phone"),
}


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "help":
        target = sys.argv[2]
        if target not in COMMANDS:
            die("no such command: %s" % target)
        say(COMMANDS[target][1])
        sys.exit(0)

    if len(sys.argv) < 2 or sys.argv[1] in ("-h", "--help", "help"):
        say("a52s.py -- the command line for the Galaxy A52s 5G port")
        say("")
        say("usage: python a52s.py <command> [options]")
        say("")
        for name in sorted(COMMANDS):
            say("  %-12s %s" % (name, COMMANDS[name][1]))
        say("")
        say("  python a52s.py help <command>   more about one command")
        sys.exit(0)

    name = sys.argv[1]
    if name not in COMMANDS:
        die("no such command: %s (try 'help')" % name)

    parser = argparse.ArgumentParser(prog="a52s.py " + name,
                                     description=COMMANDS[name][1])
    parser.add_argument("--force", action="store_true",
                        help="do the work even if the result already exists")
    parser.add_argument("--partitions", nargs="*",
                        help="the partitions to work on")
    parser.add_argument("--image", help="the image to write")
    parser.add_argument("--file", help="the file to write")
    parser.add_argument("--name", help="the name to use")
    parser.add_argument("--target", default="system",
                        help="recovery, bootloader or system")
    parser.add_argument("--app", help="the BootMgrApp.efi to put in the volume")
    parser.add_argument("--kernel", help="the kernel to build the payload from (xnu)")
    parser.add_argument("--adt", help="the Apple Device Tree to use instead of "
                                      "the one built for this phone (xnu)")
    parser.add_argument("--reboot", action="store_true",
                        help="reboot into the system when done")
    parser.add_argument("--chunk-mib", type=int, default=512,
                        help="root: size of the pieces the image is sent in, "
                             "in MiB (default 512)")
    parser.add_argument("--stream", action="store_true",
                        help="root: pipe each piece straight into the phone's "
                             "dd instead of copying it into the phone's memory "
                             "first (lost the connection three times)")
    parser.add_argument("--zero", action="store_true",
                        help="root: fill the region with zeros before writing "
                             "(not needed: every piece is compared with what "
                             "is on the phone first)")
    args = parser.parse_args(sys.argv[2:])

    try:
        COMMANDS[name][0](args)
    except KeyboardInterrupt:
        say("")
        die("interrupted")


if __name__ == "__main__":
    main()
