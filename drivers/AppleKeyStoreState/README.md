# AppleKeyStoreState

AppleKeyStore state, key wrapping, soft screen-lock, and reference-key selector handling.

Used with `aks=1`.

Key wrapping is software: the device key derives from the identity the board returns through `native_aks_device_id`, and the board must return one. This is not hardware data protection.

On macOS builds (`XNU_TARGET_OS_OSX`), selectors `17`, `31`, and `35` return `kIOReturnNotFound` (`0xe00002f0`) for per-user bag handles (`< -3` except `AKSHandle.systemKeychain = -6`) while keeping the device state and configuration (`aks_get_configuration`, selector `31`, encoding `gp = 0` so `MKBDeviceGetGracePeriod` and Lock Screen settings succeed) on `-3..0` and `-6` (`DeviceHandle=6`, queried by `dasd` and `ProactiveSupport` for Class C unlock status), so `LocalAuthentication` verifies the login password through PAM/OpenDirectory without blocking Class C background tasks. Selectors `8` and `32` (`aks_lock_device`) latch a software screen-lock flag on device/system handles (`-3..0`, `-6`) without affecting key wrapping or state queries, so empty-passcode selector `9` (`MKBUnlockDevice(NULL, NULL)`) returns `kIOReturnNotPermitted` (`0xe00002e2`) and `loginwindow` shows the Lock Screen login UI on wake while non-empty passcode unlock clears the latch.

Selector `43` (`0x2b`, `aks_ref_key_*`, implemented in `NativeKeyStoreRefKey.h`) provides a canonical ASN.1 DER TLV/dict codec, key-class validation (rejecting `kKeyClassAkpu = 12` with `kIOReturnNotFound`), ACL evaluation (`"dacl"`, `"oe"`, `"od"`, `"odel"`, rejecting `"prp": true` and passcode/biometry constraints with `0xe007c008`, and rejecting asymmetric `kt != 0` with `0xe00002c7`), and all 8 symmetric ref-key operations (`"oc"`, `"oe"`, `"ow"`, `"od"`, `"ouw"`, `"ocwe"`, `"ocww"`, `"odel"`). Ref-key blobs (`'UXRK'`) and ciphertexts (`'UXRC'`) are encrypted and authenticated with `deviceKey()` + `wrapTag`/`wrapStream`. Selector `43` is enabled by default on iPadOS/iOS builds, disabled by default on macOS builds, and controllable via the `aks-refkey` boot-arg or weak `native_aks_ref_key_enabled()` hook.

`NativeKeyStoreIdentityFile.h` provides a reusable persistent Data-volume identity file safeguard for `/private/var/.unixnu-aks-identity-v1` (device binding, `VNODE_LOOKUP_NOFOLLOW_ANY`, regular root-owned `0600` single-link check, read-only auto-load by default).

Optional weak callbacks `native_aks_per_user_not_found`, `native_aks_soft_screen_lock`, `native_aks_ref_key_enabled`, `native_aks_keybag_enabled`, `native_aks_passcode_reset`, `native_aks_keybag_now_seconds`, `native_aks_keybag_write_slot`, `native_aks_keybag_alloc_scratch`, `native_aks_keybag_free_scratch`, `native_aks_keybag_lock`, `native_aks_keybag_unlock`, and `native_aks_call_detail` allow board-level overrides and per-handle telemetry.

Pure-integer, constant-time software keybag and passcode verification support (opt-in via `aks-keybag=1`; recovery wipe via `passcode-reset=1`):

- `NativeKeyStoreCrypto.h` provides freestanding SHA-256, HMAC-SHA-256, PBKDF2-HMAC-SHA-256, algebraic constant-time AES-256, RFC 3394 AES-256 Key Wrap/Unwrap, BLAKE2b-512, and single-lane Argon2id v1.3 (zero lookup tables, zero heap allocations, zero FP/NEON instructions).
- `NativeKeyStoreKeybag.h` provides a non-encrypting dual-slot 4 KiB keybag covering protection classes A/B/C/D/P (`akpu`), monotonic generations with SHA-256 integrity, torn-write recovery, fail-closed dual corruption (`0xe00002e2`), two-phase passcode changes, backoff (`0,0,0,0,60,300,900,900,3600` seconds returning `0xe007c008` strictly on passcode operations), ownership enrollment state, and `'UXKW'` RFC 3394 wrapping with transparent legacy blob unwrap compatibility.
- `NativeKeyStoreKeybagFile.h` provides the `/private/var/.unixnu-aks-keybag-v1` persistence safeguard (`VNODE_LOOKUP_NOFOLLOW_ANY`, expected Data device check, root-owned `0600` single-link validation, `F_FULLFSYNC` with `VNOP_FSYNC` fallback only on `EINVAL`/`ENOTTY`/`ENOTSUP`).
- `NativeKeyStorePasscodePolicy.h` provides a bounded passcode-only credential context and policy evaluator that rejects biometry, companion, SEP, TRM, and restricted environment keys with `-14` and zeroizes secrets on removal or expiry.
- Exported C entry points: `native_aks_keybag_load_slots`, `native_aks_verify_passcode_kernel`, `native_aks_set_passcode_kernel`, `native_aks_remove_passcode_kernel`, `native_aks_enroll_ownership_kernel`, and `native_aks_query_keybag_state`. When `aks-keybag=1` is enabled and the keybag is initialized, selector `42` (`aks_verify_password`) verifies device passcodes (returning `kIOReturnNotFound` on per-user handles when `perUserNotFoundEnabled()` is active) and selector `84` (`aks_fv_owners_exist`, sub-op `17`) reports ownership status.

Run host tests with `python3 test_closed_boundary.py` and `python3 test_keybag_crypto.py`.

Build and interface details: [documentation](https://unixnu.com/reference/components). Component sources and dependencies: [catalog](https://unixnu.com/reference/components).
