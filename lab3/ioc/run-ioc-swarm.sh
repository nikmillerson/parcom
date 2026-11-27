#!/usr/bin/env bash
# Запуск из parallel_mpi или из ioc_v2_melnikov/ioc на одноузловом Swarm.
set -euo pipefail
if [[ -d ioc_v2_melnikov/ioc ]]; then cd ioc_v2_melnikov/ioc; fi
for input in ioc.cpp dataset/sources.txt dataset/iocs.txt; do
    [[ -f "$input" ]] || { echo "Не найден $input в $PWD" >&2; exit 1; }
done

stack_dir="$HOME/parallel-programming/parallel_docker_mpi"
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
(( ${#workers[@]} >= 4 )) || { echo 'Для пяти MPI-процессов нужны master и четыре worker на этом ноутбуке.' >&2; exit 1; }
workers=("${workers[@]:0:4}")
job=$("${d[@]}" exec "$master" mktemp -d /tmp/ioc.XXXXXXXX)
tmp=$(mktemp -d)
cleanup() {
    for container in "$master" "${workers[@]}"; do
        "${d[@]}" exec "$container" rm -rf -- "$job" >/dev/null 2>&1 || true
    done
    rm -rf -- "$tmp"
}
trap cleanup EXIT
echo "Сборка $PWD/ioc.cpp"
"${d[@]}" cp ioc.cpp "$master:$job/"
"${d[@]}" cp dataset "$master:$job/"
"${d[@]}" exec -w "$job" "$master" mpicxx -std=c++17 -O2 -DOMPI_SKIP_MPICXX=1 ioc.cpp -o mpi_ioc
"${d[@]}" cp "$master:$job/mpi_ioc" "$tmp/mpi_ioc"
cat > "$tmp/rank.sh" <<'RANK'
printf 'MPI rank %s/%s | container %s\n' "$OMPI_COMM_WORLD_RANK" "$OMPI_COMM_WORLD_SIZE" "$(hostname)"
exec ./mpi_ioc dataset/sources.txt dataset/iocs.txt --report ioc_report.txt
RANK
"${d[@]}" cp "$tmp/rank.sh" "$master:$job/"
echo 'localhost slots=1' > "$tmp/hosts"
for w in "${workers[@]}"; do
    "${d[@]}" exec "$w" mkdir -p "$job"
    for file in dataset "$tmp/mpi_ioc" "$tmp/rank.sh"; do "${d[@]}" cp "$file" "$w:$job/"; done
    "${d[@]}" inspect -f '{{(index .NetworkSettings.Networks "openmp_stack_default").IPAddress}} slots=1' "$w" >> "$tmp/hosts"
done
"${d[@]}" cp "$tmp/hosts" "$master:$job/"
subnet=$("${d[@]}" network inspect -f '{{(index .IPAM.Config 0).Subnet}}' openmp_stack_default)
"${d[@]}" ps -f label=com.docker.stack.namespace=openmp_stack --format 'table {{.ID}}\t{{.Names}}'
echo 'Запуск IOC через mpiexec -np 5'
"${d[@]}" exec -w "$job" "$master" mpiexec --allow-run-as-root --hostfile hosts -np 5 --map-by node \
    --mca pml ob1 --mca btl self,tcp --mca btl_tcp_if_include "$subnet" --mca oob_tcp_if_include "$subnet" \
    --wdir "$job" /bin/sh ./rank.sh
"${d[@]}" cp "$master:$job/ioc_report.txt" "$tmp/ioc_report.txt"
cp "$tmp/ioc_report.txt" ./ioc_report.txt
echo "Отчёт: $PWD/ioc_report.txt"
