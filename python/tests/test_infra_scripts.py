"""Runs the infra/ shell scripts against a fake `gcloud` that logs its arguments."""
import os
import subprocess
from pathlib import Path

import pytest

INFRA = Path(__file__).resolve().parents[2] / "infra"
SCRIPTS = ["preflight.sh", "stage.sh", "create_vm.sh", "startup.sh", "fetch_result.sh", "teardown.sh",
           "create_watcher.sh", "watch_startup.sh", "delete_watcher.sh"]

FAKE_GCLOUD = r"""#!/usr/bin/env bash
echo "$*" >> "$FAKE_LOG"
pos=(); for a in "$@"; do [[ "$a" == --project=* ]] || pos+=("$a"); done; set -- "${pos[@]}"
args=" $* "
case "$args" in
  *" compute instances describe "*) [ -n "${FAKE_INSTANCE_EXISTS:-}" ] && { echo RUNNING; exit 0; }; exit 1 ;;
  *" compute regions describe "*)
    echo "{\"quotas\": [{\"metric\": \"C2D_CPUS\", \"limit\": ${FAKE_C2D:-96}, \"usage\": 0},"
    echo " {\"metric\": \"PREEMPTIBLE_CPUS\", \"limit\": ${FAKE_PREEMPT:-0}, \"usage\": 0}]}" ;;
  *" compute project-info describe "*)
    echo "{\"quotas\": [{\"metric\": \"CPUS_ALL_REGIONS\", \"limit\": ${FAKE_CPUS_ALL:-96}, \"usage\": 0}]}" ;;
  *" storage ls "*) [ -n "${FAKE_LS_OK:-}" ] && exit 0; exit 1 ;;
  *" storage buckets describe "*) exit 0 ;;
  *" iam service-accounts describe "*|*" iam roles describe "*) [ -n "${FAKE_IAM_EXISTS:-}" ] && exit 0; exit 1 ;;
  *" storage objects describe "*) echo "${FAKE_SIZE:-10}" ;;
  *" storage cp "*)
    dst="${@: -1}"
    if [[ "$dst" != gs://* ]]; then
      [ -d "$dst" ] && dst="$dst/$(basename "${@: -2:1}")"
      head -c "${FAKE_LOCAL_SIZE:-${FAKE_SIZE:-10}}" /dev/zero > "$dst"
    fi ;;
  *" config get-value account"*) echo someone@example.com ;;
  *" projects describe "*) echo p ;;
esac
exit 0
"""


@pytest.fixture
def env(tmp_path):
    bindir = tmp_path / "bin"
    bindir.mkdir()
    fake = bindir / "gcloud"
    fake.write_text(FAKE_GCLOUD)
    fake.chmod(0o755)
    abs_dir = tmp_path / "abs"
    abs_dir.mkdir()
    (abs_dir / "meta.json").write_text("{}")
    cfg = tmp_path / "config.env"
    cfg.write_text(f"PROJECT=p\nZONE=us-central1-a\nMACHINE=c2d-highmem-56\nINSTANCE=pk-train\nBUCKET=b\n"
                   f"RUN=r\nABS=medium500\nBETTING=medium\nMAX_HOURS=1\nPRICE=0.91\nTHREADS=56\nDISK_GB=50\n"
                   f"ABS_DIR={abs_dir}\nRESULTS_DIR={tmp_path / 'results'}\n")
    e = {**os.environ, "PATH": f"{bindir}:{os.environ['PATH']}", "CONFIG": str(cfg),
         "FAKE_LOG": str(tmp_path / "gcloud.log")}
    e["tmp"] = str(tmp_path)
    return e


def sh(env, script, *args, cwd=None, stdin=""):
    return subprocess.run(["bash", str(INFRA / script), *args], env=env, cwd=cwd, input=stdin,
                          capture_output=True, text=True)


def log(env):
    p = Path(env["FAKE_LOG"])
    return p.read_text() if p.exists() else ""


def git_repo(tmp):
    repo = Path(tmp) / "repo"
    repo.mkdir()
    run = lambda *a: subprocess.run(["git", *a], cwd=repo, check=True, capture_output=True)  # noqa: E731
    run("init", "-q")
    (repo / "f.txt").write_text("x")
    run("add", ".")
    run("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "init")
    sha = subprocess.run(["git", "rev-parse", "--short=12", "HEAD"], cwd=repo, capture_output=True,
                         text=True).stdout.strip()
    return repo, sha


def test_all_scripts_pass_bash_n():
    for s in SCRIPTS + ["lib.sh"]:
        r = subprocess.run(["bash", "-n", str(INFRA / s)], capture_output=True, text=True)
        assert r.returncode == 0, (s, r.stderr)


def test_create_vm_uses_spot_stop_and_storage_scope(env):
    repo, sha = git_repo(env["tmp"])
    env["FAKE_LS_OK"] = "1"
    r = sh(env, "create_vm.sh", cwd=repo)
    assert r.returncode == 0, r.stderr
    create = [line for line in log(env).splitlines() if "instances create" in line][0]
    for flag in ("--provisioning-model=SPOT", "--instance-termination-action=STOP", "--scopes=storage-rw",
                 "--machine-type=c2d-highmem-56", f"pk-src-sha={sha}", "startup-script="):
        assert flag in create


def test_create_vm_refuses_existing_instance(env):
    repo, _ = git_repo(env["tmp"])
    env["FAKE_LS_OK"] = env["FAKE_INSTANCE_EXISTS"] = "1"
    r = sh(env, "create_vm.sh", cwd=repo)
    assert r.returncode != 0
    assert "instances create" not in log(env)


def test_create_vm_refuses_unstaged_source(env):
    repo, _ = git_repo(env["tmp"])
    r = sh(env, "create_vm.sh", cwd=repo)
    assert r.returncode != 0
    assert "instances create" not in log(env)


def test_stage_uploads_tarball_named_by_sha(env):
    repo, sha = git_repo(env["tmp"])
    r = sh(env, "stage.sh", cwd=repo)
    assert r.returncode == 0, r.stderr
    assert f"gs://b/src/src-{sha}.tar.gz" in log(env)
    assert "gs://b/abstraction/medium500/" in log(env)  # absent remotely (ls fails) -> uploaded


def test_stage_refuses_dirty_tree(env):
    repo, _ = git_repo(env["tmp"])
    (repo / "f.txt").write_text("changed")
    r = sh(env, "stage.sh", cwd=repo)
    assert r.returncode != 0
    assert "storage cp" not in log(env)


def test_teardown_refuses_without_fetched_result(env):
    r = sh(env, "teardown.sh", stdin="yes\n")
    assert r.returncode != 0
    assert "instances delete" not in log(env)


def test_fetch_then_teardown_deletes_after_yes(env):
    env["FAKE_SIZE"] = "10"
    assert sh(env, "fetch_result.sh").returncode == 0
    r = sh(env, "teardown.sh", stdin="yes\n")
    assert r.returncode == 0, r.stderr
    assert "compute instances delete pk-train" in log(env)


def test_teardown_needs_typed_yes(env):
    assert sh(env, "fetch_result.sh").returncode == 0
    r = sh(env, "teardown.sh", stdin="y\n")
    assert r.returncode != 0
    assert "instances delete" not in log(env)


def test_fetch_fails_on_size_mismatch(env):
    env["FAKE_SIZE"], env["FAKE_LOCAL_SIZE"] = "10", "7"
    r = sh(env, "fetch_result.sh")
    assert r.returncode != 0
    assert sh(env, "teardown.sh", stdin="yes\n").returncode != 0


def test_preflight_fails_on_low_c2d_quota(env):
    env["FAKE_C2D"], env["FAKE_PREEMPT"] = "24", "0"
    r = sh(env, "preflight.sh")
    assert r.returncode != 0
    assert "C2D_CPUS" in r.stdout + r.stderr


def test_preflight_passes_with_enough_quota(env):
    env["FAKE_C2D"] = "96"
    r = sh(env, "preflight.sh")
    assert r.returncode == 0, r.stdout + r.stderr


def test_preflight_c3d_checks_cpus_all_regions(env):
    cfg = Path(env["CONFIG"])
    cfg.write_text(cfg.read_text().replace("MACHINE=c2d-highmem-56", "MACHINE=c3d-highcpu-90"))
    env["FAKE_CPUS_ALL"] = "96"
    assert sh(env, "preflight.sh").returncode == 0
    env["FAKE_CPUS_ALL"] = "64"
    r = sh(env, "preflight.sh")
    assert r.returncode != 0
    assert "CPUS_ALL_REGIONS" in r.stdout + r.stderr


def test_startup_uses_pruned_pgo_probe_and_30m_checkpoints():
    text = (INFRA / "startup.sh").read_text()
    assert "--threads 4" in text and "--prune-after 500000" in text
    assert "--checkpoint-minutes 30" in text


def test_create_vm_passes_train_flags(env):
    repo, _ = git_repo(env["tmp"])
    env["FAKE_LS_OK"] = "1"
    cfg = Path(env["CONFIG"])
    cfg.write_text(cfg.read_text() + 'TRAIN_FLAGS="--prune-after 0 --strategy-every 8"\n')
    assert sh(env, "create_vm.sh", cwd=repo).returncode == 0
    assert "pk-train-flags=--prune-after 0 --strategy-every 8" in log(env)


def test_startup_builds_native_and_appends_train_flags():
    text = (INFRA / "startup.sh").read_text()
    assert "-DPK_NATIVE=ON" in text
    assert "$TRAIN_FLAGS" in text.split("TRAIN_CMD=", 1)[1].splitlines()[0]


def test_training_unit_runs_niced_so_ssh_stays_responsive():
    assert "-p Nice=10" in (INFRA / "startup.sh").read_text()


# --- cloud watcher VM (create_watcher.sh) ---------------------------------------------------

def test_create_watcher_makes_private_e2_micro_with_own_service_account(env):
    repo, sha = git_repo(env["tmp"])
    env["FAKE_LS_OK"] = "1"
    r = sh(env, "create_watcher.sh", cwd=repo)
    assert r.returncode == 0, r.stderr
    create = [l for l in log(env).splitlines() if "instances create pk-watch" in l][0]
    for flag in ("--machine-type=e2-micro", "--no-address", "--zone=us-central1-a",
                 "--service-account=pk-watcher@p.iam.gserviceaccount.com", "--scopes=cloud-platform",
                 "--boot-disk-type=pd-standard", f"pk-src-sha={sha}", "startup-script="):
        assert flag in create, flag
    assert "--provisioning-model=SPOT" not in create  # the watcher must not be preemptible


def test_create_watcher_role_can_only_get_start_stop(env):
    repo, _ = git_repo(env["tmp"])
    env["FAKE_LS_OK"] = "1"
    assert sh(env, "create_watcher.sh", cwd=repo).returncode == 0
    role = [l for l in log(env).splitlines() if "iam roles create" in l][0]
    perms = role.split("--permissions=", 1)[1].split()[0].split(",")
    assert set(perms) == {"compute.instances.get", "compute.instances.start", "compute.instances.stop"}


def test_create_watcher_enables_private_google_access_and_uploads_config(env):
    repo, _ = git_repo(env["tmp"])
    env["FAKE_LS_OK"] = "1"
    assert sh(env, "create_watcher.sh", cwd=repo).returncode == 0
    text = log(env)
    assert "subnets update default --region=us-central1 --enable-private-ip-google-access" in text
    assert "gs://b/watch/config.env" in text
    assert "roles/storage.objectUser" in text


def test_create_watcher_refuses_existing_instance(env):
    repo, _ = git_repo(env["tmp"])
    env["FAKE_LS_OK"] = env["FAKE_INSTANCE_EXISTS"] = "1"
    assert sh(env, "create_watcher.sh", cwd=repo).returncode != 0
    assert "instances create" not in log(env)


def test_create_watcher_requires_staged_source(env):
    repo, _ = git_repo(env["tmp"])
    assert sh(env, "create_watcher.sh", cwd=repo).returncode != 0
    assert "instances create" not in log(env)


def test_watch_startup_restarts_on_failure_and_logs_to_console():
    text = (INFRA / "watch_startup.sh").read_text()
    assert "Restart=on-failure" in text
    assert "StandardOutput=journal+console" in text
    assert "poker_agent.cloud_watch" in text


def test_delete_watcher_only_deletes_the_watcher(env):
    r = sh(env, "delete_watcher.sh", stdin="yes\n")
    assert r.returncode == 0, r.stderr
    deletes = [l for l in log(env).splitlines() if " delete " in f" {l} "]
    assert deletes and all("pk-watch" in l and "pk-train" not in l for l in deletes)
