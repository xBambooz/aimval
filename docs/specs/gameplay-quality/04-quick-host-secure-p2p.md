# P1 — One-click secure private player-hosted duels
Goal: Duels sidebar > Quick Host. Existing native server remains authoritative at 128 Hz; no port forwarding, admin rights or manual router setup. Private/unranked only. Disclose host advantage and direct-mode IP exposure.
## Architecture
- Reuse dedicated server simulation via bundled, signed, version-matched headless child. Least privilege and Windows job object, isolated working directory and private authenticated IPC. No public admin/web panel, shell construction or launcher credentials. Exit with lobby.
- Prototype transport adapter around engine/net/include/av/net/transport.hpp and udp_socket.hpp. Preferred candidate: Valve GameNetworkingSockets open-source ICE/P2P; alternate libdatachannel (ICE/DTLS, unordered unreliable data channels). Preserve existing reliability/ordering, MTU, and tick semantics. Steamworks SDR/auth/signaling are not supplied automatically by open-source GNS. No homemade crypto.
- Existing lobby VPS supplies HTTPS/WSS authenticated signaling and room membership, short-lived single-use signed join credentials bound to session, roles and transport peer identity/key. Room codes are not credentials. Validate fingerprints/identity, replay, expiry and ICE consent. Do not expose credentials in logs.
- Use direct UDP where consented; offer relay-only privacy option and automatic TURN fallback for CGNAT/symmetric NAT/restrictive firewalls. Operate authenticated TURN (e.g. coturn) near Sydney/OCE and other target regions; NAE can coordinate without relaying all gameplay. Scoped time-limited relay credentials, bandwidth/rate quotas, egress restrictions and abuse controls. No open relay.
- Threat model malicious host/client, malformed packets, RCE, resource exhaustion, amplification, replay, LAN/loopback/metadata access and secret theft. Strict bounded message lengths/enums/state, no remote filesystem paths, commands, arbitrary downloads or scripts; sandbox worker, signed updates, pinned patched dependencies/SBOM, fuzz/sanitizer CI and independent security review. Encryption does not guarantee RCE prevention.
- UI: Quick Host, map/rules, invite code/link, ready state, direct/relay badge and RTT, stop, reconnect, explicit failures. Keep dedicated flow and don't award ranked/trusted progression or dev privilege from local hosts.
## Release gates
Prototype transport interoperability; actual dual NAT, CGNAT, IPv6, UDP blocked/TURN, reconnect, host crash and credential replay/expiry tests. Fuzz parser and validate security isolation. Compare p50/p95/p99 RTT/jitter/loss and server tick time against NAE using two OCE networks; nearby relay required when direct fails. No guaranteed RTT. Feature flag off until security and QA pass.
## References
https://github.com/ValveSoftware/GameNetworkingSockets
https://github.com/ValveSoftware/GameNetworkingSockets/blob/master/README_P2P.md
https://github.com/paullouisageneau/libdatachannel
https://www.rfc-editor.org/rfc/rfc8831.html
https://www.rfc-editor.org/rfc/rfc8827.html
