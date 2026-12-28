# UniXNU's own start-up jobs

Made with the functions of UniXNU's `scripts/build-boot-runtime.py` at 45d3308, unchanged. UniXNU puts them into launchd's cache; here they would go to `/Library/LaunchDaemons` (root:wheel, 0644). **None is installed yet.**

| Job | What it does | Here |
|---|---|---|
| `powerlog-after-unlock` | Restarts `PerfPowerServices` once when it does not hold its database after the login: battery history in System Settings | try first; needed only if `lsof -p $(pgrep -x PerfPowerServices)` does not show `CurrentPowerlog.PLSQL` |
| `icon-cache.generation` | Clears the icon caches when the Metal driver changed | needs `gpu-build.json` in the driver bundle, which ours does not carry yet |
| `spotlight-off` | Turns indexing off | only if indexing costs us something (`mdutil -a -s`); it takes the search away |
| `securetoken-disable` | Marks local users so that a password change does not fail at the missing Secure Enclave | changes the owner's account record: only after the owner's yes, first on a throwaway user |
