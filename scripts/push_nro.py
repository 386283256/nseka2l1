"""把 dist/switch/nseka2l1.nro 推送到 Switch 的 SD 卡（通过 sys-ftpd）。

为什么不用 ftplib.storbinary：
    Switch 上的 sys-ftpd 在传完几十 MB 之后**常常直接断开数据连接并回 426**，
    可实际上文件已经完整落地。storbinary 把 426 当异常抛出，于是每次推送都
    “失败”，并在远端留下一个 nseka2l1.nro.tmp。

这里的做法：
    1. 先删掉上次残留的 .tmp（避免占空间、避免误判）；
    2. 用 transfercmd 自己搬数据（256KB 一块），传完主动 close；
    3. 结尾的响应**宽容处理**（426 / 421 一律忽略）；
    4. 用「远端 size == 本地 size」作为成功判据，再用 RETR 算一次 MD5 复核；
    5. 先删旧 nro 再 rename，避免 FAT 上覆盖失败。

用法：
    python scripts/push_nro.py            # 推送并校验
    python scripts/push_nro.py --no-md5   # 只校验大小（快，省一次 43MB 回传）
"""

import argparse
import hashlib
import os
import sys
import time

import ftplib

HOST = "192.168.31.85"
PORT = 5000
REMOTE = "/switch/nseka2l1/nseka2l1.nro"
LOCAL = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                     "dist", "switch", "nseka2l1.nro")

CHUNK = 256 * 1024


def md5_of_file(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest().upper()


def md5_of_remote(ftp, path):
    h = hashlib.md5()

    def cb(data):
        h.update(data)

    ftp.retrbinary("RETR " + path, cb, blocksize=64 * 1024)
    return h.hexdigest().upper()


def connect():
    ftp = ftplib.FTP()
    ftp.connect(HOST, PORT, timeout=30)
    ftp.login()
    ftp.set_pasv(True)
    # 二进制模式必须是 TYPE I，否则 FAT 上的换行处理会改字节
    ftp.voidcmd("TYPE I")
    return ftp


def remote_size(ftp, path):
    try:
        return ftp.size(path)
    except Exception:
        return None


def cleanup_temp(ftp):
    """删掉目录下所有 .tmp（上次异常中断留下的）。"""
    base = os.path.dirname(REMOTE)

    try:
        names = ftp.nlst(base)
    except Exception:
        return

    for full in names:
        name = os.path.basename(full)

        if name.endswith(".tmp"):
            try:
                ftp.delete(full)
                print("  cleaned stale:", name)
            except Exception:
                pass


def send_file(ftp, local, tmp_remote):
    """把本地文件写进远端 tmp；对结尾的 426 宽容处理。"""
    size = os.path.getsize(local)

    conn = ftp.transfercmd("STOR " + tmp_remote)
    sent = 0

    try:
        with open(local, "rb") as f:
            while True:
                block = f.read(CHUNK)

                if not block:
                    break

                conn.sendall(block)
                sent += len(block)

                pct = sent * 100 // size
                sys.stdout.write("\r  upload {:3d}% ({}/{} MB)".format(
                    pct, sent >> 20, size >> 20))
                sys.stdout.flush()
    finally:
        conn.close()
        print()

    # 结尾响应：成功会回 226，很多 ftpd 这里直接断链回 426。
    # 一律吞掉，改用文件大小判定。
    try:
        ftp.voidresp()
    except Exception as exc:
        print("  note: closing response was", type(exc).__name__, "(ignored)")

    return sent


def push(verify_md5=True):
    if not os.path.exists(LOCAL):
        print("local build not found:", LOCAL)
        return False

    local_size = os.path.getsize(LOCAL)
    local_md5 = md5_of_file(LOCAL)
    print("local  : {} bytes  md5={}".format(local_size, local_md5))

    for attempt in range(1, 4):
        print("attempt {} ...".format(attempt))

        try:
            ftp = connect()
        except Exception as exc:
            print("  connect failed:", exc)
            time.sleep(3)
            continue

        try:
            cleanup_temp(ftp)

            tmp_remote = REMOTE + ".tmp"
            send_file(ftp, LOCAL, tmp_remote)

            got = remote_size(ftp, tmp_remote)
            print("  remote tmp size:", got)

            if got != local_size:
                print("  SIZE MISMATCH, retry")
                continue

            # 先删旧的（FAT 上 rename 不能覆盖）
            if remote_size(ftp, REMOTE) is not None:
                try:
                    ftp.delete(REMOTE)
                except Exception as exc:
                    print("  delete old failed:", exc)

            try:
                ftp.rename(tmp_remote, REMOTE)
            except Exception as exc:
                print("  rename failed:", exc)
                continue

            final = remote_size(ftp, REMOTE)
            print("  final size:", final)

            if final != local_size:
                print("  FINAL SIZE MISMATCH")
                continue

            if verify_md5:
                remote_md5 = md5_of_remote(ftp, REMOTE)
                print("  remote md5:", remote_md5)

                if remote_md5 != local_md5:
                    print("  MD5 MISMATCH")
                    continue

            print("OK")
            return True

        except Exception as exc:
            print("  attempt error:", exc)

        finally:
            try:
                ftp.quit()
            except Exception:
                pass

        time.sleep(3)

    return False


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--no-md5", action="store_true", help="skip full md5 re-download")
    args = parser.parse_args()

    if not push(verify_md5=not args.no_md5):
        print("PUSH FAILED")
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
