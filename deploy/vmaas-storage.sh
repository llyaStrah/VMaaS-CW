#!/usr/bin/env bash
# Restores the VMaaS data layout on the data disk (D:) at boot, without
# /etc/fstab entries:
#
#   <data disk> ->  $DATA_MOUNT            (ntfs3, owned by uid/gid 1000)
#   vmaas-docker.img -> /var/lib/docker    (ext4 loop image, Docker + containerd)
#   vmaas-libvirt/base -> /var/lib/libvirt/images/base   (read-only base images)
#   vmaas-libvirt/disks -> /var/lib/libvirt/images/vmaas (VM overlays, seed ISOs)
#
# Every step is idempotent, so the script is safe to run on a live system.
# Installed as /usr/local/sbin/vmaas-storage and driven by vmaas-storage.service.

set -euo pipefail

DATA_DISK=${VMAAS_DATA_DISK:-UUID=286EDB366EDAFB8E}
DATA_MOUNT=${VMAAS_DATA_MOUNT:-/run/media/ilya/Новый том}
DOCKER_IMAGE=${VMAAS_DOCKER_IMAGE:-$DATA_MOUNT/vmaas-docker.img}
DOCKER_ROOT=${VMAAS_DOCKER_ROOT:-/var/lib/docker}
BASE_HOST=${VMAAS_BASE_HOST:-$DATA_MOUNT/vmaas-libvirt/base}
BASE_TARGET=${VMAAS_BASE_TARGET:-/var/lib/libvirt/images/base}
DISKS_HOST=${VMAAS_DISKS_HOST:-$DATA_MOUNT/vmaas-libvirt/disks}
DISKS_TARGET=${VMAAS_DISKS_TARGET:-/var/lib/libvirt/images/vmaas}
DATA_MOUNT_OPTS=${VMAAS_DATA_MOUNT_OPTS:-rw,nosuid,nodev,uid=1000,gid=1000,acl,iocharset=utf8,prealloc}

log() { printf 'vmaas-storage: %s\n' "$*"; }
is_mounted() { mountpoint -q -- "$1"; }

mount_data_disk() {
    if is_mounted "$DATA_MOUNT"; then
        log "$DATA_MOUNT already mounted"
        return 0
    fi
    log "mounting $DATA_DISK at $DATA_MOUNT"
    mkdir -p "$DATA_MOUNT"
    if ! mount -t ntfs3 -o "$DATA_MOUNT_OPTS" "$DATA_DISK" "$DATA_MOUNT"; then
        # Older kernels name the driver ntfs3 in /proc/filesystems too, but a
        # util-linux mount may still need the type; let the kernel decide then.
        mount -o "$DATA_MOUNT_OPTS" "$DATA_DISK" "$DATA_MOUNT"
    fi
}

mount_docker_root() {
    if is_mounted "$DOCKER_ROOT"; then
        log "$DOCKER_ROOT already mounted"
        return 0
    fi
    if [[ ! -f $DOCKER_IMAGE ]]; then
        log "missing $DOCKER_IMAGE: cannot mount $DOCKER_ROOT"
        return 1
    fi
    log "mounting $DOCKER_IMAGE at $DOCKER_ROOT"
    mkdir -p "$DOCKER_ROOT"
    mount -o loop,noatime "$DOCKER_IMAGE" "$DOCKER_ROOT"
}

bind_pool() {
    local host_dir=$1 target=$2
    mkdir -p "$host_dir" "$target"
    if is_mounted "$target"; then
        log "$target already mounted"
        return 0
    fi
    log "bind-mounting $host_dir at $target"
    mount --bind "$host_dir" "$target"
}

start() {
    mount_data_disk
    mount_docker_root
    bind_pool "$BASE_HOST" "$BASE_TARGET"
    bind_pool "$DISKS_HOST" "$DISKS_TARGET"
}

stop() {
    local target
    for target in "$DISKS_TARGET" "$BASE_TARGET" "$DOCKER_ROOT" "$DATA_MOUNT"; do
        if is_mounted "$target"; then
            umount "$target" || log "could not unmount $target (still busy)"
        fi
    done
}

status() {
    local target
    for target in "$DATA_MOUNT" "$DOCKER_ROOT" "$BASE_TARGET" "$DISKS_TARGET"; do
        if is_mounted "$target"; then
            printf 'mounted     %s\n' "$target"
        else
            printf 'not mounted %s\n' "$target"
        fi
    done
}

if [[ $EUID -ne 0 ]]; then
    printf 'vmaas-storage: must run as root\n' >&2
    exit 1
fi

case ${1:-start} in
    start) start ;;
    stop) stop ;;
    status) status ;;
    *)
        printf 'usage: %s {start|stop|status}\n' "$0" >&2
        exit 2
        ;;
esac
