#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
binary=bin/mpi_sqli
stack_dir="${MPI_STACK_DIR:-$HOME/parallel-programming/parallel_docker_mpi}"
for file in "$binary" targets.xml "$stack_dir/docker-compose.swarm.yml"; do
    [[ -r "$file" ]] || { echo "Не найден файл: $file" >&2; exit 1; }
done
[[ -x "$binary" ]] || { echo "$binary должен быть исполняемым" >&2; exit 1; }
echo "Бинарник: $(realpath "$binary")"
checksum=$(sha256sum "$binary")
echo "SHA-256: ${checksum%% *}"
image=127.0.0.1:5000/mpi
if docker info >/dev/null 2>&1; then d=(docker); else d=(sudo docker); fi
if [[ $("${d[@]}" info -f '{{.Swarm.LocalNodeState}}') == inactive ]]; then
    addr=$(ip -4 route get 1.1.1.1 | awk '{for(i=1;i<=NF;i++) if($i=="src") print $(i+1)}')
    "${d[@]}" swarm init --advertise-addr "$addr" >/dev/null
fi
"${d[@]}" image inspect "$image" >/dev/null 2>&1 || "${d[@]}" build -t "$image" "$stack_dir"
"${d[@]}" stack deploy --resolve-image never --detach=false -c "$stack_dir/docker-compose.swarm.yml" openmp_stack
"${d[@]}" node ls
"${d[@]}" stack services openmp_stack --format 'table {{.Name}}\t{{.Replicas}}'

master=$("${d[@]}" ps -q -f label=com.docker.swarm.service.name=openmp_stack_master)
mapfile -t workers < <("${d[@]}" ps -q -f label=com.docker.swarm.service.name=openmp_stack_worker)
(( ${#workers[@]} >= 2 )) || { echo 'Для трёх MPI-процессов нужны master и два worker на этом ноутбуке.' >&2; exit 1; }
workers=("${workers[@]:0:2}")
job=$("${d[@]}" exec "$master" mktemp -d /tmp/sqli.XXXXXXXX)
tmp=$(mktemp -d)
cleanup() {
    for container in "$master" "${workers[@]}"; do
        "${d[@]}" exec "$container" rm -rf -- "$job" >/dev/null 2>&1 || true
    done
    rm -rf -- "$tmp"
}
trap cleanup EXIT
"${d[@]}" cp targets.xml "$master:$job/"
cat > "$tmp/rank.sh" <<'RANK'
set -eu
printf '%s  mpi_sqli\n' "$1" | sha256sum --check --status
printf 'MPI rank %s/%s | container %s | SHA-256 OK\n' "$OMPI_COMM_WORLD_RANK" "$OMPI_COMM_WORLD_SIZE" "$(hostname)"
exec ./mpi_sqli targets.xml quick 30 - --dry-run
RANK
"${d[@]}" cp "$binary" "$master:$job/"
"${d[@]}" cp "$tmp/rank.sh" "$master:$job/"
echo 'localhost slots=1' > "$tmp/hosts"
for w in "${workers[@]}"; do
    "${d[@]}" exec "$w" mkdir -p "$job"
    for file in "$binary" "$tmp/rank.sh"; do "${d[@]}" cp "$file" "$w:$job/"; done
    "${d[@]}" inspect -f '{{(index .NetworkSettings.Networks "openmp_stack_default").IPAddress}} slots=1' "$w" >> "$tmp/hosts"
done
"${d[@]}" cp "$tmp/hosts" "$master:$job/"
subnet=$("${d[@]}" network inspect -f '{{(index .IPAM.Config 0).Subnet}}' openmp_stack_default)
"${d[@]}" ps -f label=com.docker.stack.namespace=openmp_stack --format 'table {{.ID}}\t{{.Names}}'
echo 'Запуск mpi_sqli в Docker Swarm: mpiexec -np 3, режим --dry-run'
"${d[@]}" exec -w "$job" "$master" mpiexec --allow-run-as-root --hostfile hosts -np 3 --map-by node \
    --mca pml ob1 --mca btl self,tcp --mca btl_tcp_if_include "$subnet" --mca oob_tcp_if_include "$subnet" \
    --wdir "$job" /bin/sh ./rank.sh "${checksum%% *}"
"${d[@]}" exec "$master" cat "$job/sqlmap_report.txt"
