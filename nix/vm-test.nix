{ testers, self }:

# NixOS VM test of services.openamp (virtual audio backend: VMs have no
# Scarlett). Checks the user services, loopback-only default, token-gated
# remote access, session persistence and engine-restart recovery.
testers.runNixOSTest {
  name = "openamp-module";

  defaults = {
    imports = [ self.nixosModules.default ];
    users.users.alice = {
      isNormalUser = true;
      uid = 1000;
      linger = true; # user services start at boot, no login needed
    };
    virtualisation.memorySize = 1536;
  };

  nodes = {
    # Defaults: loopback only.
    local = { pkgs, ... }: {
      environment.systemPackages = [ pkgs.jq ];
      services.openamp = {
        enable = true;
        user = "alice";
        engine.backend = "virtual";
      };
    };

    # Explicit remote opt-in with a token (test-only token in the store).
    remote = { pkgs, ... }: {
      services.openamp = {
        enable = true;
        user = "alice";
        engine.backend = "virtual";
        control = {
          listen = "0.0.0.0";
          remoteAccess = true;
          tokenFile = "${pkgs.writeText "token" "test-token-0123456789abcdef"}";
          allowHosts = [ "remote" ];
          openFirewall = true;
        };
      };
    };

    client = { pkgs, ... }: {
      environment.systemPackages = [ pkgs.curl ];
    };
  };

  testScript = ''
    import json

    def state(m):
        return json.loads(m.succeed("curl -fsS http://127.0.0.1:8484/api/state"))

    start_all()

    with subtest("user services come up and the engine is connected"):
        for m in (local, remote):
            m.wait_for_unit("multi-user.target")
            m.wait_for_unit("user@1000.service")
            m.wait_for_unit("openamp-engine.service", "alice")
            m.wait_for_unit("openamp-control.service", "alice")
            m.wait_until_succeeds("curl -fsS http://127.0.0.1:8484/healthz", timeout=60)
            m.wait_until_succeeds(
                "curl -fsS http://127.0.0.1:8484/api/state | grep -q '\"connected\":true'", timeout=60)
        s = state(local)
        assert any(n["id"] == "amp" for n in s["graph"]["nodes"]), s
        local.succeed("curl -fsS http://127.0.0.1:8484/ | grep -q '<title>OpenAmp</title>'")
        # App-launcher entry (fuzzel & co.) with its icon and launcher script.
        local.succeed("grep -q '^Name=OpenAmp' /run/current-system/sw/share/applications/openamp.desktop")
        local.succeed("test -f /run/current-system/sw/share/icons/hicolor/scalable/apps/openamp.svg")
        local.succeed("grep -q 'localhost:8484' $(grep -oP '^Exec=\\K\\S+' /run/current-system/sw/share/applications/openamp.desktop)")

    with subtest("default is loopback only; socket and state are private"):
        addrs = local.succeed("ss -ltnH 'sport = :8484' | awk '{print $4}'").split()
        assert addrs == ["127.0.0.1:8484"], addrs
        local.succeed("test $(stat -c %a /run/user/1000/openamp) = 700")
        local.succeed("test $(stat -c %a /run/user/1000/openamp/engine.sock) = 600")
        local.wait_until_succeeds("test -f /home/alice/.local/state/openamp/session.json", timeout=30)
        local.succeed("test $(stat -c %a /home/alice/.local/state/openamp) = 700")

    reverb_mix_is_042 = "jq -e '.nodes[] | select(.id == \"reverb\") | .params.mix | . > 0.4199 and . < 0.4201'"

    with subtest("UI commands reach the engine"):
        local.succeed(
            "curl -fsS -H 'x-openamp: 1' -H 'content-type: application/json' "
            "--data '{\"_tag\":\"SetParam\",\"node\":\"reverb\",\"param\":\"mix\",\"value\":0.42}' "
            "http://127.0.0.1:8484/api/rpc | grep -q '\"ok\":true'")
        local.succeed(
            f"su alice -c 'openamp-ctl --socket /run/user/1000/openamp/engine.sock get_graph' | {reverb_mix_is_042}")

    with subtest("engine restart: control reconnects and restores the rig"):
        local.succeed("systemctl --user -M alice@ restart openamp-engine.service")
        local.wait_until_succeeds(
            f"su alice -c 'openamp-ctl --socket /run/user/1000/openamp/engine.sock get_graph' | {reverb_mix_is_042}",
            timeout=60)

    with subtest("remote access needs the token"):
        remote.wait_for_open_port(8484)
        client.succeed("test $(curl -s -o /dev/null -w '%{http_code}' http://remote:8484/api/state) = 401")
        client.succeed(
            "curl -fsS -H 'Authorization: Bearer test-token-0123456789abcdef' http://remote:8484/api/state | grep -q '\"connected\":true'")
        client.succeed(
            "curl -fsS -c /tmp/jar 'http://remote:8484/login?token=test-token-0123456789abcdef' -o /dev/null && "
            "curl -fsS -b /tmp/jar http://remote:8484/api/state | grep -q graph")
        client.succeed("test $(curl -s -o /dev/null -w '%{http_code}' -H 'Host: evil.example' "
                       "-H 'Authorization: Bearer test-token-0123456789abcdef' http://remote:8484/api/state) = 421")
        client.fail("curl -fsS --max-time 5 http://local:8484/healthz")
  '';
}
