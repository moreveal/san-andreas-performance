"""Private diagnostic of scoped Windows Firewall rules for a staged GTA executable.

This can establish direct program firewall coverage. An ordinary process still
has broker/helper and local IPC access. Never authorize semantic replay from
this report alone.
"""

import argparse
import hashlib
import json
import os
import subprocess
from pathlib import Path

from fixture import MARKER, reparse


QUERY = r'''
$ErrorActionPreference = 'Stop'
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = [Security.Principal.WindowsPrincipal]::new($identity)
$admin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
$profiles = @(Get-NetFirewallProfile -PolicyStore ActiveStore | ForEach-Object {
    @{ name = $_.Name; enabled = ([string]$_.Enabled -eq 'True'); local_rules = ([string]$_.AllowLocalFirewallRules -ne 'False') }
})
$services = @(Get-Service BFE,MpsSvc | ForEach-Object { @{ name = $_.Name; running = ($_.Status -eq 'Running') } })
$rules = @(foreach ($direction in 'Inbound','Outbound') {
    $name = $env:SAPBENCH_FIREWALL_RULE + '-' + $direction
    $matching = @(Get-NetFirewallRule -PolicyStore ActiveStore -Name $name -ErrorAction SilentlyContinue)
    if ($matching.Count -ne 1) { @{direction = $direction; valid = $false; count = $matching.Count}; continue }
    $r = $matching[0]
    $app = $r | Get-NetFirewallApplicationFilter
    $address = $r | Get-NetFirewallAddressFilter
    $port = $r | Get-NetFirewallPortFilter
    $svc = $r | Get-NetFirewallServiceFilter
    $iface = $r | Get-NetFirewallInterfaceFilter
    $iftype = $r | Get-NetFirewallInterfaceTypeFilter
    $security = $r | Get-NetFirewallSecurityFilter
    $valid = ([string]$r.Enabled -eq 'True' -and [string]$r.Action -eq 'Block' -and
        [string]$r.Direction -eq $direction -and [string]$r.Profile -eq 'Any' -and
        [string]$r.PrimaryStatus -eq 'OK' -and [string]$r.PolicyStoreSourceType -eq 'Local' -and
        [string]$r.EnforcementStatus -eq 'Full' -and [string]$app.Program -ieq $env:SAPBENCH_FIREWALL_EXE -and
        ([string]$app.Package -in @('', 'Any')) -and
        ($address.LocalAddress -join ',') -eq 'Any' -and ($address.RemoteAddress -join ',') -eq 'Any' -and
        [string]$port.Protocol -eq 'Any' -and ($port.LocalPort -join ',') -eq 'Any' -and
        ($port.RemotePort -join ',') -eq 'Any' -and [string]$svc.Service -eq 'Any' -and
        ($iface.InterfaceAlias -join ',') -eq 'Any' -and ($iftype.InterfaceType -join ',') -eq 'Any' -and
        [string]$security.Authentication -eq 'NotRequired' -and [string]$security.Encryption -eq 'NotRequired' -and
        [string]$security.LocalUser -eq 'Any' -and [string]$security.RemoteUser -eq 'Any' -and
        [string]$security.RemoteMachine -eq 'Any' -and -not $security.OverrideBlockRules)
    @{direction = $direction; valid = $valid; count = 1; enforcement = [string]$r.EnforcementStatus }
})
@{administrator = $admin; profiles = $profiles; services = $services; rules = $rules} | ConvertTo-Json -Depth 6 -Compress
'''


def staged_executable(root):
    root = root.absolute()
    if any(reparse(path) for path in (root, *root.parents)):
        raise ValueError('redirected fixture path')
    root = root.resolve(strict=True)
    marker_path = root / MARKER
    exe = root / 'gta_sa.exe'
    if reparse(marker_path) or reparse(exe) or not exe.is_file():
        raise ValueError('missing or redirected game fixture')
    marker = json.loads(marker_path.read_text(encoding='utf-8'))
    if marker.get('kind') not in ('standalone_boot_fixture', 'session_replay_fixture') or marker.get('schema_version') != 1:
        raise ValueError('only a staged boot or replay fixture is supported')
    source = Path(marker['source']).resolve(strict=True)
    if root == source or root.is_relative_to(source) or source.is_relative_to(root):
        raise ValueError('fixture overlaps the selected game installation')
    return exe


def inspect(root, setup_plan=False):
    exe = staged_executable(root)
    name = 'SAPBench-Offline-' + hashlib.sha256(str(exe).casefold().encode('utf-8')).hexdigest()[:24]
    env = {**os.environ, 'SAPBENCH_FIREWALL_EXE': str(exe), 'SAPBENCH_FIREWALL_RULE': name}
    result = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', QUERY],
                            capture_output=True, text=True, env=env, check=True, timeout=30)
    status = json.loads(result.stdout)
    profiles = status['profiles']
    services = status['services']
    rules = status['rules']
    prerequisites = ({i['name'] for i in profiles} == {'Domain', 'Private', 'Public'}
                     and all(i['enabled'] and i['local_rules'] for i in profiles)
                     and {i['name'] for i in services} == {'BFE', 'MpsSvc'}
                     and all(i['running'] for i in services))
    covered = prerequisites and {r['direction'] for r in rules} == {'Inbound', 'Outbound'} and all(r['valid'] for r in rules)
    report = {'kind': 'scoped_firewall_diagnostic', 'schema_version': 1, 'program': str(exe),
              'rule_prefix': name, **status, 'direct_program_firewall_verified': covered,
              'setup_ready': prerequisites and status['administrator'] and all(r['count'] == 0 or r['valid'] for r in rules),
              'network_isolation_verified': False, 'replay_authorized': False,
              'limitation': 'Program firewall policy does not isolate other processes, brokers or local IPC.'}
    if setup_plan:
        # Print a reviewable setup only; the helper never mutates the host firewall.
        escaped = str(exe).replace("'", "''")
        report['commands_if_setup_ready'] = [
            f"New-NetFirewallRule -PolicyStore PersistentStore -Name '{name}-{direction}' "
            f"-DisplayName 'SAPBench staged GTA {direction} block' -Program '{escaped}' "
            f"-Direction {direction} -Action Block -Enabled True -Profile Any -Protocol Any "
            '-LocalAddress Any -RemoteAddress Any -InterfaceType Any -EdgeTraversalPolicy Block'
            for direction in ('Inbound', 'Outbound') if not any(r['direction'] == direction and r['valid'] for r in rules)
        ] if report['setup_ready'] else []
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('fixture', type=Path)
    parser.add_argument('--setup-plan', action='store_true', help='print exact program-scoped setup commands when prerequisites pass')
    args = parser.parse_args()
    try:
        report = inspect(args.fixture, args.setup_plan)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        parser.exit(1, f'network_isolation: {error}\n')
    print(json.dumps(report, indent=2))
    return 0 if report['direct_program_firewall_verified'] else 2


if __name__ == '__main__':
    raise SystemExit(main())
