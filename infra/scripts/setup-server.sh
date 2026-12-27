# Runs once on the server's machine, as root (ADR 0017). Embedded in user data by
# infra/lib/server-stack.ts, which sets IMAGE, BUCKET and REGION.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
apt-get -o DPkg::Lock::Timeout=600 update
apt-get -o DPkg::Lock::Timeout=600 install -y docker.io

# The data volume is the only disk without partitions.
disk=""
for _ in $(seq 60); do
  for d in $(lsblk -dnpo NAME,TYPE | awk '$2 == "disk" {print $1}'); do
    if [ "$(lsblk -no NAME "$d" | wc -l)" -eq 1 ]; then disk=$d; fi
  done
  if [ -n "$disk" ]; then break; fi
  sleep 2
done
# Never format a disk that already holds something.
blkid "$disk" || mkfs.ext4 -q -L vindex-data "$disk"
mkdir -p /data
echo 'LABEL=vindex-data /data ext4 defaults,nofail 0 2' >>/etc/fstab
mount /data
chown 10001:10001 /data

# Made here, readable by root only: never in the template, in user data or in a log.
install -d -m 700 /etc/vindex
(
  umask 077
  cat >/etc/vindex/env <<EOF
VINDEX_READ_TOKEN=$(openssl rand -hex 32)
VINDEX_WRITE_TOKEN=$(openssl rand -hex 32)
VINDEX_LISTEN=127.0.0.1:8080
VINDEX_MAX_MEMORY=1073741824
VINDEX_S3_URL=s3://$BUCKET/server
AWS_REGION=$REGION
EOF
)

# On the host's network: the machine's role is out of reach from a container network, because the
# metadata service allows one hop only. The server itself listens on localhost.
cat >/etc/systemd/system/vindex-server.service <<EOF
[Unit]
Requires=docker.service
After=docker.service network-online.target
RequiresMountsFor=/data
StartLimitIntervalSec=0
[Service]
ExecStartPre=-/usr/bin/docker rm -f vindex
ExecStart=/usr/bin/docker run --rm --name vindex --network host --read-only --tmpfs /tmp --cap-drop ALL --security-opt no-new-privileges --env-file /etc/vindex/env -v /data:/data $IMAGE
ExecStop=/usr/bin/docker stop -t 60 vindex
TimeoutStopSec=90
Restart=always
RestartSec=1
[Install]
WantedBy=multi-user.target
EOF
echo "$IMAGE" >/etc/vindex/image
docker pull "$IMAGE"
systemctl daemon-reload
systemctl enable --now vindex-server
