# Boot and update requirement flowdown<!-- {#boot_update_flowdown} -->

This page traces each boot and in-orbit update requirement to its public source
and its tests. The sources are SUIT and MCUboot documents. SUIT conformance is
not asserted. HIL: NOT RUN.

## Sources and baseline

Source texts are paraphrased. RFC 9124 and RFC 9019 are Informational RFCs.
MCUboot has no requirement numbers, so its document headings identify sections.
The restricted documents SAVOIR-GS-001 and SAVOIR-GS-002 were not used.

| Document | Identity | SHA-256 of inspected local source |
| --- | --- | --- |
| [RFC 9124](https://www.rfc-editor.org/rfc/rfc9124) | January 2022; sections 4.3 and 4.5 | `0a1647c36503262689791fe2853dd6a450314ea8b8a7f9add65c806a6319d354` |
| [RFC 9019](https://www.rfc-editor.org/rfc/rfc9019) | April 2021; sections 3, 4, 4.1, 6 and 7 | `b29e6c39ff2db10cb4c138c0c45bd47a478386a6b053b02129b3704efa1008e6` |
| [MCUboot design.md](https://github.com/mcu-tools/mcuboot/blob/ee39e2d694bd827ffd1bebbce2f571a9154e6ec2/docs/design.md) | revision `ee39e2d694bd827ffd1bebbce2f571a9154e6ec2` | `8d23b015f9e60dd49a80b44c5c9eee0a3e3b8928abae78064541f8ee64d57c13` |

| Repository | Committed implementation/test baseline |
| --- | --- |
| k-fsw | `2399dd22778851905491f4ca5f62020e83833057` |
| kfsw-platform | `7ee75b432b4d6020c12bd1b305538ff8fd161d26` |
| kfsw-services | `098cc91ca2e3e576dd00d811040e4cebb38cb171` |

These hashes identify the reviewed inputs only. Review the matrix again when a
source changes. The
[Golden build checks and selector corrections](https://github.com/dgonzalez97/k-fsw/commit/fa946f71d7487ef7880d90924367e36dfa361d2b)
were added after this baseline.

The manifest is `tests/requirements/boot-update/requirements.json`, with the
schema in `tests/requirements/release/schema.json`.

- Each local requirement lists its parents and exact test cases, or `none` with a
  reason.
- Several local requirements can refine one public parent. None covers the whole
  parent alone.
- Boot attempts, store history, Golden selection, budget refills and startup
  supervision are K-FSW recovery policy beyond RFC 9019.

## Coverage rules

| Status | Meaning |
| --- | --- |
| `covered` | Existing named tests cover the allocated local obligation. |
| `partially` | An existing selector and at least one missing verification. |
| `gap` | No existing selector covers the obligation. |
| `not applicable` | Scope tailoring with a reason. |
| `DEVIATION` | Documented exception to a parent requirement, counted separately from gaps. |
| `not allocated` in the HIL column | Software-only obligation or a tailored/deviation row. It does not mean physical PASS. |

HIL: NOT RUN for this flowdown. A selector names an available test and does not
record a pass. A missing mechanism stays a gap even when a nearby API has tests.
Physical acceptance, signing-facility assurance and qualification need separate
evidence.

| Selector | Rule |
| --- | --- |
| Software column | Unit cases, Python build-gate regressions and hosted Robot cases tagged `software`. |
| Physical column | Only Robot cases tagged `physical`. |
| Python | Names a class directly inheriting an imported `unittest.TestCase` and its method. |
| Unit | Names the ZTEST suite and case exactly, including `test_`. The directory's `testcase.yaml` gives the Twister scenario. The matrix states non-default and conditional variants. |
| Robot | Uses the file's default suite name and exact test name. It does not execute the fixture. |

The checker confirms that each named test is declared. It does not check
preprocessor reachability or run anything. The restart fixtures must reuse one
flash file.

**Golden build gate.** `tools/ci/golden.py` builds the complete composition and
checks its generated `.config`, devicetree partition and signed-image fit. On
NUCLEO-L496ZG it also requires the FWU lite/CSP server function in the linked
ELF. BOOT-014 still needs runtime evidence that the consumer starts and handles
an update.

**Signature validation.** The suite `tests/unit/platform_mcuboot_auth` runs
MCUboot's real `bootutil_img_validate` on simulated flash, with SHA-256 and
TinyCrypt ECDSA P-256 verification.

| Image | Result |
| --- | --- |
| Signed with the run's trust anchor | Accepted |
| Signed with another key | Rejected without signature verification |
| Unsigned, with a valid digest | Rejected without signature verification |
| Signed, with one payload byte flipped | Rejected without signature verification |
| Signed with another key, carrying the trusted KEYHASH | Rejected by ECDSA |
| Altered payload, recomputed SHA-256 TLV and original signature | Rejected by ECDSA |

The algorithm comes from `app/sysbuild.conf`. The key comes from
`KFSW_MCUBOOT_KEY`.

| `KFSW_MCUBOOT_KEY` | Trust anchor |
| --- | --- |
| Names a file | That key. Public development keys are rejected. |
| Set, but does not name a file | Configuration fails. |
| Unset | `~/.config/kfsw/mcuboot-signing-key.pem`, as in the project scripts. Public development keys are rejected. |
| Unset with no default file, as in CI | Freshly generated key. Nothing about the project key is checked. |

To prove the project key was used, look for `trust anchor: project` in the log.
Only the public key and signed test inputs enter the build output. See the suite
README for how to run it.

This is software evidence for BOOT-001 outside the pinned baseline. The physical
gap remains.

## Hosted interrupted staging selectors

Eight software Robot cases in `tests/hil/fwu.robot` interrupt FTP and lite
uploads at erase pages 1/80 and committed bytes 512/65,536. The
[FWU checkpoint matrix](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu/README.md#hosted-staging-recovery-h2)
lists them. `tests/requirements/software.json` requires them in the ROBOT job.
Registration alone is no runtime PASS.

## Counts

Each local identifier and each unique
`(document, section, original requirement ID)` parent counts once.

| Local requirement status | Count |
| --- | ---: |
| covered | 6 |
| partially | 25 |
| gap | 8 |
| not applicable | 15 |
| DEVIATION | 1 |
| Total | 55 |

There are 33 local requirements with verification gaps.
They contain 43 missing verification entries, listed below.

| Parent disposition | Count |
| --- | ---: |
| applicable | 30 |
| deviation | 2 |
| not_applicable | 15 |
| Total unique parents | 47 |

All 35 RFC 9124 requirements are accounted for: 21 security and 14 usability.
Their dispositions are 19 applicable, 1 deviation and 15 not applicable.
Parent applicability does not assert complete coverage; use every child and its gaps.

## Traceability matrix

| Source parent(s) | Local requirement and obligation | Unit / software Robot test | Physical Robot test | Status |
| --- | --- | --- | --- | --- |
| RFC 9124 section 4.3.4 REQ.SEC.AUTHENTIC<br>RFC 9124 section 4.3.8 REQ.SEC.AUTH.EXEC<br>RFC 9019 section 4.1<br>MCUboot design.md, Integrity check<br>MCUboot design.md, Security | **KFSW-BOOT-001**: Authenticate the flight image before MCUboot invokes it; a transfer checksum alone shall not authorize execution. | [`mcuboot_auth.test_project_signature_is_accepted`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/unit/platform_mcuboot_auth/src/main.c)<br>[`mcuboot_auth.test_other_key_signature_is_rejected`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/unit/platform_mcuboot_auth/src/main.c)<br>[`mcuboot_auth.test_unsigned_image_is_rejected`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/unit/platform_mcuboot_auth/src/main.c)<br>[`mcuboot_auth.test_payload_byte_flip_is_rejected`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/unit/platform_mcuboot_auth/src/main.c)<br>[`mcuboot_auth.test_replaced_keyhash_signature_is_rejected`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/unit/platform_mcuboot_auth/src/main.c)<br>[`mcuboot_auth.test_recomputed_digest_signature_is_rejected`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/unit/platform_mcuboot_auth/src/main.c) (kfsw.platform.mcuboot_auth; real bootutil validation, working-tree addition) | none; see gap list | partially |
| RFC 9019 section 4.1<br>RFC 9124 section 4.3.8 REQ.SEC.AUTH.EXEC<br>MCUboot design.md, Integrity check | **KFSW-BOOT-002**: Validate Golden bounds, reset vector and signature before selecting its fixed execution address in place. If both images are invalid, reject them without mounting the boot store. | [`mcuboot_hook.test_reject_slot0_vector_body_overflow_and_tlv_overflow`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_mcuboot_hook/src/main.c)<br>[`mcuboot_hook.test_bad_signature_and_both_invalid_skip_mount`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_mcuboot_hook/src/main.c)<br>[`mcuboot_swap.test_real_signed_golden_selection`](https://github.com/dgonzalez97/k-fsw/blob/develop/tests/unit/platform_mcuboot_swap/src/main.c) | none; see gap list | partially |
| MCUboot design.md, Swap using offset (without using scratch)<br>RFC 9019 section 4.1 | **KFSW-BOOT-003**: Place a normal candidate after the offset sector and reserve the MCUboot trailer without altering adjacent flash. | [`services_fwu.test_write_offset_skips_a_whole_sector`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_max_size_reserves_the_offset_and_the_trailer`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_full_capacity_preserves_adjacent_flash`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>Hosted partial scope: offset-sector placement and primary/adjacent containment; no bootloader trailer transition. | [`Fwu / CAN Update Keeps Both Images Readable`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu.robot) | covered |
| MCUboot design.md, Boot swap types<br>RFC 9019 section 4.1 | **KFSW-BOOT-004**: Trial an unconfirmed candidate, revert it on the next reset, and retain a confirmed candidate on later resets. | [`mcuboot_swap.test_trial_revert_and_confirm`](https://github.com/dgonzalez97/k-fsw/blob/develop/tests/unit/platform_mcuboot_swap/src/main.c) | [`Fwu / CAN Update Keeps Both Images Readable`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu.robot) | covered |
| MCUboot design.md, Boot swap types<br>RFC 9019 section 4.1 | **KFSW-BOOT-005**: Allow application confirmation and report write failures; Golden shall never confirm the primary image. | [`zz_boot_confirmation.test_golden_never_confirms_primary`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_boot_diagnostics/src/main.c) (kfsw.services.boot_diagnostics.application; CONFIRMATION_TEST=ON; CONFIG_KFSW_GOLDEN_IMAGE=n)<br>[`zz_boot_confirmation.test_golden_never_confirms_primary`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_boot_diagnostics/src/main.c) (kfsw.services.boot_diagnostics.golden; CONFIRMATION_TEST=ON; CONFIG_KFSW_GOLDEN_IMAGE=y) | [`Fwu / CAN Update Keeps Both Images Readable`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu.robot)<br>none; see gap list | partially |
| RFC 9019 section 4.1<br>MCUboot design.md, Boot swap types | **KFSW-BOOT-006**: Spend one available boot attempt per primary entry, including a trial, while allowing a trial at zero budget so MCUboot can complete its trial/revert policy. | [`boot_choice.test_decision_table`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_boot_choice/src/main.c)<br>[`mcuboot_hook.test_primary_trial_and_last_attempt`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_mcuboot_hook/src/main.c) | [`Fwu / Interrupted CAN Updates Spend One Boot Attempt Per Reset`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu.robot) | covered |
| RFC 9019 section 4.1 | **KFSW-BOOT-007**: Recover the last valid budget and entry records from bounded history; use the compiled budget for absent/damaged records, and avoid repair erases on store refusal. | [`boot_store.test_mount_refusal_and_entry_upgrade`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_boot_store/src/main.c)<br>[`boot_store.test_with_history_a_damaged_budget_record_continues`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_boot_store/src/main.c)<br>[`mcuboot_hook.test_store_fault_never_selects_golden_or_writes`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_mcuboot_hook/src/main.c)<br>[`mcuboot_hook.test_empty_or_damaged_budget_uses_compiled_maximum`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_mcuboot_hook/src/main.c) | none; see gap list | partially |
| RFC 9019 section 4.1 | **KFSW-BOOT-008**: Select valid Golden after budget exhaustion or invalid primary; latch repeated Golden entries and saturate the transition counter. | [`boot_choice.test_entries_and_latch`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_boot_choice/src/main.c)<br>[`mcuboot_hook.test_golden_latch_and_invalid_primary`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_mcuboot_hook/src/main.c) | none; see gap list | partially |
| RFC 9019 section 4.1 | **KFSW-BOOT-009**: Refill the attempt budget on explicit ground action, successful activation or configured stable run; bounds changes and persistence restoration shall not grant fresh attempts. | [`boot_budget.test_ground_parameter_refills_and_limits`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_boot_budget/src/main.c)<br>[`boot_budget.test_fwu_install_refills`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_boot_budget/src/main.c)<br>[`boot_budget.test_stable_run_refills_a_spent_budget`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_boot_budget/src/main.c)<br>[`boot_budget.test_scheduled_stable_refill`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_boot_budget/src/main.c) (kfsw.services.boot_budget.stable; CONFIG_KFSW_BOOT_BUDGET_STABLE_S=1)<br>[`boot_budget.test_failed_write_preserves_cached_budget`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_boot_budget/src/main.c) | none; see gap list | partially |
| RFC 9019 section 4<br>RFC 9019 section 4.1 | **KFSW-BOOT-010**: Supervise healthy startup stages and transfer watchdog feeding to runtime after readiness. | [`startup_supervision.test_healthy_stages_reach_runtime`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_startup_supervision/src/main.c) (kfsw.services.startup_supervision.healthy; SCENARIO=1) | [`Boot / NUCLEO Reports Boot And Ready`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/boot.robot) (boot/ready markers only)<br>none; see gap list | partially |
| RFC 9019 section 4<br>RFC 9019 section 4.1 | **KFSW-BOOT-011**: Latch startup expiry or watchdog takeover failure and stop feeding. Diagnose a stalled system workqueue and report feed failures. | [`startup_supervision.test_an_expired_stage_latches_and_starves`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_startup_supervision/src/main.c) (kfsw.services.startup_supervision.stage_expiry; SCENARIO=2)<br>[`startup_supervision.test_a_stalled_system_workqueue_is_diagnosed`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_startup_supervision/src/main.c) (kfsw.services.startup_supervision.queue_blocked; SCENARIO=3; kfsw.services.startup_supervision.queue_busy; SCENARIO=4)<br>[`startup_supervision.test_a_failed_takeover_latches_and_starves`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_startup_supervision/src/main.c) (kfsw.services.startup_supervision.takeover_failure; SCENARIO=5)<br>[`startup_supervision.test_a_failed_feed_is_reported`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_startup_supervision/src/main.c) (kfsw.services.startup_supervision.feed_failure; SCENARIO=6) | none; see gap list | partially |
| MCUboot design.md, Resumed swaps<br>MCUboot design.md, Reset recovery<br>RFC 9019 section 3 | **KFSW-BOOT-012**: Complete interrupted MCUboot swaps and reverts before the boot hook exposes Golden recovery. | [`mcuboot_swap.test_resume_before_golden_choice`](https://github.com/dgonzalez97/k-fsw/blob/develop/tests/unit/platform_mcuboot_swap/src/main.c) | none; see gap list | partially |
| RFC 9019 section 4.1 | **KFSW-BOOT-013**: Expose persisted image identity, trial attempts, revert reason and Golden entry evidence; reject damaged diagnostic records. | [`boot_diagnostics.test_write_restart_recover_verify`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_boot_diagnostics/src/main.c) (kfsw.services.boot_diagnostics; restart with the same flash file to exercise recovery branch)<br>[`boot_budget.test_evidence_parameters_and_reserved_offset`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_boot_budget/src/main.c) | none; see gap list | partially |
| RFC 9019 section 4.1 | **KFSW-BOOT-014**: Keep an update consumer available in the NUCLEO Golden composition and stage images at offset 1, with FWU lite linked and confirm-at-start off (config/profiles/nucleo-golden.conf). | `tests/golden-test.py` exercises the configuration and linked-symbol gates in `test_nucleo_golden_resolved_configuration` and `test_nucleo_golden_requires_linked_fwu_csp_consumer`. `tools/ci/golden.py` checks the resolved configuration, offset and linked FWU lite/CSP server function in the Golden ELF. Consumer execution remains a gap. | none; see gap list | partially |
| RFC 9019 section 3<br>MCUboot design.md, Swap using offset (without using scratch) | **KFSW-FWU-001**: Bound staging to the configured slot, reject empty/oversize/out-of-order writes, and preserve adjacent flash. | [`services_fwu.test_begin_rejects_an_empty_image`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_begin_rejects_an_image_larger_than_the_slot`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_write_rejects_a_gap`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_accepted_image_reaches_flash_at_the_write_offset`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_full_capacity_preserves_adjacent_flash`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>Hosted partial scope: exact partial staging extent, restart and containment through fresh upload; bounds rejection stays in unit tests. | [`Fwu / CAN Update Keeps Both Images Readable`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu.robot) | covered |
| RFC 9019 section 3 | **KFSW-FWU-002**: Read back the declared stored bytes and verify transfer integrity before explicit activation; digest or CRC failure shall retain a diagnosable failed session. | [`services_fwu.test_digest_verifies_exact_stored_bytes_then_explicit_activation`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_correct_crc_with_wrong_digest_is_rejected_and_owner_retained`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_validation_rejects_flash_read_failure`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>Hosted partial scope: stored byte count, CRC32 and SHA-256 after recovery, with explicit lite verification before activation. | none; see gap list | partially |
| RFC 9019 section 3<br>RFC 9124 section 4.3.21 REQ.SEC.MFST.CONST | **KFSW-FWU-003**: Bind a session to its owner, descriptor and generation; reject stale mutations and cross-owner conflicts without erasing a successor. | [`services_fwu.test_remote_owner_excludes_local_and_other_principals`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_digest_begin_resumes_only_exact_owner_identity_and_descriptor`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_abort_tombstone_and_stale_handles_cannot_mutate_successor`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c) | none; see gap list | partially |
| RFC 9124 section 4.5.13 REQ.USE.PARSE<br>RFC 9019 section 6 | **KFSW-FWU-004**: Parse bounded FWU-lite messages with exact lengths and versions and correlate replies with the current request, transfer and generation. | [`services_fwu_lite.test_wire_layout`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite/src/main.c)<br>[`services_fwu_lite.test_codec_rejects_trailing_and_truncation`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite/src/main.c)<br>[`services_fwu_lite.test_oversize_before_narrowing`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite/src/main.c)<br>[`services_fwu_lite.test_unsupported_version`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite/src/main.c)<br>[`fwu_lite_client.test_wrong_generation`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite_client/src/main.c)<br>[`fwu_lite_client.test_wrong_request`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite_client/src/main.c)<br>[`fwu_lite_client.test_wrong_transfer`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite_client/src/main.c) | not allocated | covered |
| RFC 9019 section 3 | **KFSW-FWU-005**: Bound retries and reply deadlines, reconcile lost transfer replies, validate resumed prefixes, and report a lost activation reply as unknown without repeating activation. | [`fwu_lite_client.test_exhaustion_then_later_invocation_resume`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite_client/src/main.c)<br>[`fwu_lite_client.test_resume_prefix_crc_checked`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite_client/src/main.c)<br>[`fwu_lite_client.test_stale_replies_share_absolute_deadline`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite_client/src/main.c)<br>[`fwu_lite_client.test_lost_activation_reply_reports_unknown_without_retry`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite_client/src/main.c)<br>[`Fwu / Direct Upload Recovers From A Link That Drops Bytes`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu.robot) | none; see gap list | partially |
| RFC 9019 section 3 | **KFSW-FWU-006**: Route only the exact reserved firmware path to the update service and retain peer ownership through FTP completion and cleanup. | [`services_ftp.test_reserved_firmware_path_matches_exactly`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_ftp/src/main.c)<br>[`services_ftp_transfer.test_firmware_uses_peer_owner_and_preserves_normal_finish`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_ftp_transfer/src/main.c)<br>[`services_ftp_transfer.test_stale_firmware_cleanup_cannot_erase_successor`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_ftp_transfer/src/main.c)<br>[`Fwu / File Transfer Route Reaches The Update Service`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>Hosted partial scope: FTP reserved-name routing through reset and fresh upload. | [`Fwu / CAN Update Keeps Both Images Readable`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu.robot) | covered |
| RFC 9124 section 4.3.13 REQ.SEC.ACCESS_CONTROL<br>RFC 9019 section 7 | **KFSW-FWU-007**: Activate over FWU lite or FTP only with the PIN of the node, independently of the sending node, transport authentication and session ownership. | `services_fwu_lite.test_activation_needs_the_pin_from_any_node` (tests/unit/services_fwu_lite/src/main.c)<br>[`services_ftp_transfer.test_firmware_needs_the_pin_and_not_a_known_node`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_ftp_transfer/src/main.c)<br>[`command_authority.test_authentication_address_shell_and_authority_are_separate`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_command_authority/src/main.c) | none; see gap list | partially |
| RFC 9019 section 3<br>RFC 9124 section 4.3.21 REQ.SEC.MFST.CONST | **KFSW-FWU-008**: Expose bounded read-only firmware files and prevent secondary-slot erase, activation or abort while readers hold that slot. | [`services_fwu_files.test_slot_files_reject_writes`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_files/src/main.c)<br>[`services_fwu_files.test_reader_blocks_erase_until_last_close`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_files/src/main.c)<br>[`services_fwu_files.test_owned_activation_and_abort_respect_secondary_reader`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_files/src/main.c) | [`Fwu / CAN Update Keeps Both Images Readable`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu.robot)<br>none; see gap list | partially |
| RFC 9019 section 3 | **KFSW-FWU-009**: Retain the original error and owner when flash write, read, flush or abort cleanup fails; restart with no active RAM session and preserve partial bytes for diagnosis. | [`services_fwu.test_failed_abort_retains_details_until_cleanup_succeeds`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu.test_remote_read_and_flush_failures_retain_handle`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu_restart.test_restart_is_idle_with_partial_image`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c) (kfsw.services.fwu.recovery; CONFIG_KFSW_FWU_RECOVERY=y; check_recovery.py restarts the fixture using the same flash file)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>Hosted partial scope: idle RAM session after restart while exact partial flash remains; flash I/O failure and retained-owner cases remain separate. | none; see gap list | partially |
| RFC 9019 section 4.1<br>RFC 9124 section 4.3.13 REQ.SEC.ACCESS_CONTROL | **KFSW-FWU-010**: Permit optional Golden replacement only from confirmed flight, with no pending swap, an authorized owner, a verified stage and no secondary reader. | [`golden_update.test_confirmed_flight_and_no_pending_swap`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>[`golden_update.test_authority_owner_and_stale_handle`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>[`golden_update.test_incomplete_or_unverified_stage`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>[`golden_update.test_reader_refuses_replacement`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c) | none; see gap list | partially |
| RFC 9124 section 4.3.4 REQ.SEC.AUTHENTIC<br>RFC 9124 section 4.3.5 REQ.SEC.AUTH.IMG_TYPE<br>RFC 9124 section 4.3.6 REQ.SEC.AUTH.IMG_LOC<br>MCUboot design.md, Security | **KFSW-FWU-011**: Before erasing Golden, validate its real signature, hash, complete TLV structure, bounds and Golden-linked reset vector. | [`golden_update.test_success_real_signature_copy_and_idempotence`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>[`golden_update.test_bad_signature_hash_header_and_tlv_never_erase`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>[`golden_update.test_signed_wrong_link_or_reset_outside_body`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>[`golden_update.test_oversize_never_erases`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c) | none; see gap list | partially |
| RFC 9019 section 3<br>RFC 9019 section 4.1 | **KFSW-FWU-012**: Copy optional Golden body before its header, validate readback, report flash failures and make repeated completion idempotent. | [`golden_update.test_success_real_signature_copy_and_idempotence`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>[`golden_update.test_erase_write_and_readback_failures_reported`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>`golden_update.test_lite_endpoint_needs_the_pin_and_returns_completion` (tests/unit/services_golden_update/src/main.c) | none; see gap list | partially |
| RFC 9019 section 3<br>RFC 9019 section 4.1 | **KFSW-FWU-013**: Retain confirmed flight if an interrupted replacement leaves Golden erased, partially written or invalid. | [`mcuboot_hook.test_interrupted_golden_copy_keeps_confirmed_flight`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/platform_mcuboot_hook/src/main.c) | none; see gap list | partially |
| RFC 9019 section 3<br>RFC 9019 section 4.1 | **KFSW-FWU-014**: Refuse Golden operations when the optional service is disabled; report a lost Golden completion reply as unknown without an automatic retry. | [`fwu_lite_client.test_golden_disabled_receiver_refuses`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite_client/src/main.c)<br>[`fwu_lite_client.test_lost_golden_reply_reports_unknown_without_retry`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_lite_client/src/main.c) | none; see gap list | partially |
| RFC 9019 section 3<br>RFC 9019 section 4.1 | **KFSW-FWU-015**: Report transfer state, stored size/checksum, explicit activation outcome and optional Golden completion/failure counters to operators. | [`services_fwu.test_status_reports_a_completed_transfer`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`golden_update.test_success_real_signature_copy_and_idempotence`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>[`golden_update.test_erase_write_and_readback_failures_reported`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted FTP Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Erased Page 1`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Erased Page 80`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Written Byte 512`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>[`Fwu / Hosted Lite Update Recovers After Written Byte 65536`](https://github.com/dgonzalez97/k-fsw/blob/904162416005c7263bcba17cd07f38a1e8acc471/tests/hil/fwu.robot)<br>Hosted partial scope: flight update status agrees with stored bytes; Golden status remains a gap. | [`Fwu / CAN Update Keeps Both Images Readable`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu.robot)<br>none; see gap list | partially |
| RFC 9124 section 4.3.2 REQ.SEC.COMPATIBLE<br>RFC 9124 section 4.3.10 REQ.SEC.AUTH.COMPATIBILITY | **KFSW-FWU-016**: Accept only firmware for the intended vendor, model, hardware revision and software compatibility class, with authenticated compatibility identifiers. | none; see gap list | none; see gap list | gap |
| RFC 9124 section 4.3.5 REQ.SEC.AUTH.IMG_TYPE<br>RFC 9124 section 4.3.6 REQ.SEC.AUTH.IMG_LOC | **KFSW-FWU-017**: Authenticate the allowed payload role and target storage location for every image, including a normal flight candidate. | [`golden_update.test_signed_wrong_link_or_reset_outside_body`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_golden_update/src/main.c)<br>none; see gap list | none; see gap list | partially |
| RFC 9124 section 4.3.11 REQ.SEC.RIGHTS<br>RFC 9019 section 7 | **KFSW-FWU-018**: Require cryptographic proof of an actor identity before treating actor-specific update rights as authenticated authority. | none; see gap list | none; see gap list | gap |
| RFC 9124 section 4.3.12 REQ.SEC.IMG.CONFIDENTIALITY<br>RFC 9019 section 7 | **KFSW-FWU-019**: Support confidential delivery of firmware payloads to their intended recipients when payload confidentiality is required. | none; see gap list | none; see gap list | gap |
| RFC 9124 section 4.3.14 REQ.SEC.MFST.CONFIDENTIALITY | **KFSW-FWU-020**: Protect sensitive update metadata in transit with selective/envelope encryption or a suitably protected transport. | none; see gap list | none; see gap list | gap |
| RFC 9124 section 4.3.15 REQ.SEC.IMG.COMPLETE_DIGEST | **KFSW-FWU-021**: Cover the full fixed-size executable storage region, including unused erased space, with authenticated integrity evidence or an explicitly justified alternative. | none; see gap list | none; see gap list | gap |
| RFC 9124 section 4.3.16 REQ.SEC.REPORTING | **KFSW-FWU-022**: Send remote update reports over a channel that authenticates and conceals their content. | none; see gap list | none; see gap list | gap |
| RFC 9124 section 4.3.18 REQ.SEC.KEY.ROTATION<br>RFC 9124 section 4.5.14 REQ.USE.DELEGATION | **KFSW-FWU-023**: Provide a controlled signing-key replacement/delegation process rooted in an existing trust anchor. | none; see gap list | none; see gap list | gap |
| RFC 9124 section 4.3.19 REQ.SEC.MFST.CHECK<br>RFC 9124 section 4.5.1 REQ.USE.MFST.PRE_CHECK<br>RFC 9124 section 4.5.2 REQ.USE.MFST.TEXT<br>RFC 9019 section 6 | **KFSW-FWU-024**: Before distribution, verify the update package and let the operator determine its compatibility, intended actions and installation preconditions. | none; see gap list | not allocated | gap |
| RFC 9124 section 4.3.21 REQ.SEC.MFST.CONST | **KFSW-FWU-025**: Keep authenticated image metadata and its interpreted values immutable from validation until use, including interference outside the session API. | [`services_fwu.test_write_after_finish_is_rejected`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu/src/main.c)<br>[`services_fwu_files.test_slot_files_reject_writes`](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/unit/services_fwu_files/src/main.c)<br>none; see gap list | none; see gap list | partially |
| RFC 9124 section 4.3.1 REQ.SEC.SEQUENCE<br>MCUboot design.md, Downgrade prevention | **KFSW-FWU-026**: Accept a correctly signed older image without enforcing a version or security-counter increase. | not allocated | not allocated | DEVIATION |
| RFC 9124 section 4.3.3 REQ.SEC.EXP | **KFSW-FWU-027**: Tailor REQ.SEC.EXP outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.3.7 REQ.SEC.AUTH.REMOTE_LOC | **KFSW-FWU-028**: Tailor REQ.SEC.AUTH.REMOTE_LOC outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.3.9 REQ.SEC.AUTH.PRECURSOR | **KFSW-FWU-029**: Tailor REQ.SEC.AUTH.PRECURSOR outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.3.17 REQ.SEC.KEY.PROTECTION | **KFSW-FWU-030**: Tailor REQ.SEC.KEY.PROTECTION outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.3.20 REQ.SEC.MFST.TRUSTED | **KFSW-FWU-031**: Tailor REQ.SEC.MFST.TRUSTED outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.5.4 REQ.USE.MFST.COMPONENT | **KFSW-FWU-032**: Tailor REQ.USE.MFST.COMPONENT outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.5.5 REQ.USE.MFST.MULTI_AUTH | **KFSW-FWU-033**: Tailor REQ.USE.MFST.MULTI_AUTH outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.5.6 REQ.USE.IMG.FORMAT | **KFSW-FWU-034**: Tailor REQ.USE.IMG.FORMAT outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.5.7 REQ.USE.IMG.NESTED | **KFSW-FWU-035**: Tailor REQ.USE.IMG.NESTED outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.5.8 REQ.USE.IMG.VERSIONS | **KFSW-FWU-036**: Tailor REQ.USE.IMG.VERSIONS outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.5.9 REQ.USE.IMG.SELECT | **KFSW-FWU-037**: Tailor REQ.USE.IMG.SELECT outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.5.10 REQ.USE.EXEC | **KFSW-FWU-038**: Tailor REQ.USE.EXEC outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.5.11 REQ.USE.LOAD | **KFSW-FWU-039**: Tailor REQ.USE.LOAD outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.5.12 REQ.USE.PAYLOAD | **KFSW-FWU-040**: Tailor REQ.USE.PAYLOAD outside the selected boot/update scope. | not allocated | not allocated | not applicable |
| RFC 9124 section 4.5.3 REQ.USE.MFST.OVERRIDE_REMOTE | **KFSW-FWU-041**: Tailor REQ.USE.MFST.OVERRIDE_REMOTE outside the selected boot/update scope. | not allocated | not allocated | not applicable |

## Tailoring and deviation

Scope is the on-device full-image composition. Off-device obligations, including
private-key custody and the signing facility, need system-level evidence.

| Local requirement | Source requirement | Reason / decision |
| --- | --- | --- |
| KFSW-FWU-026 | RFC 9124 section 4.3.1 REQ.SEC.SEQUENCE, MCUboot design.md, Downgrade prevention | **DEVIATION**. The MCUboot configuration in `app/sysbuild/mcuboot.conf` disables both downgrade checks. Image versions and manifest sequences are separate controls. K-FSW permits older signed images and does not enforce a monotonic manifest sequence. |
| KFSW-FWU-027 | RFC 9124 section 4.3.3 REQ.SEC.EXP | Expiration enforcement is conditional on a secure clock and expiring update metadata; this path has neither an expiration field nor a secure update-expiry clock. |
| KFSW-FWU-028 | RFC 9124 section 4.3.7 REQ.SEC.AUTH.REMOTE_LOC | The target accepts pushed bytes and does not dereference a payload URI; there is no remote resource location to authenticate. |
| KFSW-FWU-029 | RFC 9124 section 4.3.9 REQ.SEC.AUTH.PRECURSOR | Only complete images are transferred; differential compression and precursor-image matching are absent. |
| KFSW-FWU-030 | RFC 9124 section 4.3.17 REQ.SEC.KEY.PROTECTION | Private signing-key custody and signing-facility isolation are outside the on-device boot/update scope; devices verify with public keys. This remains a system-level operational obligation. |
| KFSW-FWU-031 | RFC 9124 section 4.3.20 REQ.SEC.MFST.TRUSTED | Protection of the package construction/signing facility is outside the on-device boot/update scope and needs separate operational evidence. |
| KFSW-FWU-032 | RFC 9124 section 4.5.4 REQ.USE.MFST.COMPONENT | No composite multi-component manifest or dependency tree is consumed; flight and optional Golden are separate full-image operations. |
| KFSW-FWU-033 | RFC 9124 section 4.5.5 REQ.USE.MFST.MULTI_AUTH | The selected image path has one signing authority and no co-signature installation rule; the node PIN is not a second signature. |
| KFSW-FWU-034 | RFC 9124 section 4.5.6 REQ.USE.IMG.FORMAT | The scope fixes the MCUboot binary image format; arbitrary ELF, HEX, compressed and configuration payloads are not update inputs. Authenticated type checks remain applicable separately. |
| KFSW-FWU-035 | RFC 9124 section 4.5.7 REQ.USE.IMG.NESTED | No nested/compressed/encrypted payload processing chain is consumed by this update composition. |
| KFSW-FWU-036 | RFC 9124 section 4.5.8 REQ.USE.IMG.VERSIONS | Full replacement images require no particular starting version. See KFSW-FWU-026 for downgrade policy. |
| KFSW-FWU-037 | RFC 9124 section 4.5.9 REQ.USE.IMG.SELECT | The device does not choose among equivalent XIP payloads listed by address; flight uses a fixed swap target and Golden uses a separate fixed-address operation. |
| KFSW-FWU-038 | RFC 9124 section 4.5.10 REQ.USE.EXEC | No executable manifest, kernel command line or general OS launch metadata is interpreted; MCUboot header/vector invocation is fixed and allocated to the boot requirements (KFSW-BOOT-001, KFSW-BOOT-002). |
| KFSW-FWU-039 | RFC 9124 section 4.5.11 REQ.USE.LOAD | No general load-time relocation, decompression or cryptographic processing metadata is consumed; the selected path executes an MCUboot XIP image. |
| KFSW-FWU-040 | RFC 9124 section 4.5.12 REQ.USE.PAYLOAD | No SUIT manifest envelope supporting optional integrated payloads is consumed; the transfer object is a complete signed MCUboot image. |
| KFSW-FWU-041 | RFC 9124 section 4.5.3 REQ.USE.MFST.OVERRIDE_REMOTE | The target accepts pushed bytes and has no payload-fetch URI or second-manifest URI override mechanism. |

## Verification backlog

Each entry names a missing test. All gaps remain open.

- KFSW-BOOT-001 (physical): Boot / Wrong Key And Altered Primary Never Execute: exercise both candidates and an already-installed altered primary on NUCLEO. The standalone rollback.sh is supporting evidence, not a Robot selector.
- KFSW-BOOT-002 (physical): Boot / Golden Starts At Its Linked Address Without Copying Flight: verify the program counter, rejected Golden signature and unchanged flight slot.
- KFSW-BOOT-005 (physical): Boot / Golden Cannot Confirm Primary: attempt confirmation through the Golden API/parameter and read the unchanged primary trailer.
- KFSW-BOOT-007 (physical): Boot / Damaged Budget History And Refused Store Preserve Evidence: inject short/bad-CRC records and a mount failure; verify fallback, unchanged records and no repair erase.
- KFSW-BOOT-008 (physical): Boot / Golden Starts In Place After Budget Exhaustion: prove the latch, one transition count, invalid-primary fallback and unchanged flight slot.
- KFSW-BOOT-009 (physical): Boot / Budget Refills Only At Authorized Boundaries: compare ground, activation, stable timer and snapshot restore across real resets, including a failed store write.
- KFSW-BOOT-010 (physical): Boot / Silicon Stage Budgets And Watchdog Feed Handoff: check silicon stage budgets and the watchdog-feed handoff to runtime.
- KFSW-BOOT-011 (physical): Boot / Expired Startup Stage Withdraws Watchdog Feeds: observe watchdog reset and recorded stage; also inject takeover/feed refusal and blocked/busy queue.
- KFSW-BOOT-012 (physical): Boot / Interrupted Offset Swap Resumes Before Golden: cut power during swap and revert sectors, then prove coherent images and effective recovery routes. Existing CAN interruptions cut staging, not swaps.
- KFSW-BOOT-013 (physical): Boot / Trial And Golden Diagnostics Survive Reset: compare image digest, attempt count, revert reason and Golden transitions before/after reset and after corrupting the record.
- KFSW-BOOT-014 (software): Runtime evidence: demonstrate the linked FWU lite/CSP consumer starts and handles an update in the NUCLEO Golden composition. The build gate verifies the resolved configuration and the linked server function.
- KFSW-BOOT-014 (physical): Fwu / Golden Recovers Flight Over CAN And UART KISS: upload, verify and restart into flight from Golden over each required transport; inspect effective routes. Standalone Golden recovery scripts have no Robot case.
- KFSW-FWU-002 (physical): Fwu / Digest Or CRC Failure Retains A Diagnosable Failed Session: inject a digest or CRC failure and prove the failed session stays diagnosable.
- KFSW-FWU-003 (physical): Fwu / Competing Owners And Stale Generations Cannot Erase Successor: interleave FTP, lite and local requests on both transports, then compare slot bytes and generation.
- KFSW-FWU-005 (physical): Fwu / Lost Activation Reply Has Unknown Outcome Without Retry: drop the reply on CAN and UART/KISS; prove one scheduling effect and bounded completion, then reconcile status.
- KFSW-FWU-007 (physical): Fwu / A Wrong PIN Cannot Activate A Verified Image: try lite activation with no PIN, a wrong PIN and another owner, and an FTP firmware upload with no PIN and a wrong PIN; prove refusal and no scheduling, then succeed.
- KFSW-FWU-008 (physical): Fwu / Open Slot Reader Excludes Mutation: hold two secondary readers over a bus transfer and prove erase/activation/abort refuse until the last close.
- KFSW-FWU-009 (physical): Fwu / Flash Failure Retains Owner And Original Error: inject write/flush/cleanup failure, query status and retry owned abort without clearing the failure or erasing a successor.
- KFSW-FWU-010 (physical): Fwu / Golden Replacement Refuses Unsafe Preconditions: reject unconfirmed flight, pending swap, wrong PIN, stale generation and open reader without erasing Golden.
- KFSW-FWU-011 (physical): Fwu / Golden Rejects Invalid Signed And Mislinked Images Before Erase: compare Golden bytes after wrong-key, corrupt-body, malformed-TLV, oversized and wrong-link candidates.
- KFSW-FWU-012 (physical): Fwu / Golden Replacement Copies And Revalidates Once: compare complete readback and completion counters, replay the request, and inject erase/write/readback failures.
- KFSW-FWU-013 (physical): Fwu / Interrupted Golden Replacement Retains Confirmed Flight: cut power after erase, body writes and partial header; prove confirmed flight boots and record the lost-Golden recovery limit.
- KFSW-FWU-014 (physical): Fwu / Disabled Golden And Lost Completion Reply Are Safe: test disabled/enabled builds, lose the completion reply and prove no automatic second replacement.
- KFSW-FWU-015 (physical): Fwu / Golden Counters And Failure Status Match Readback: query completion/failure evidence for an enabled Golden update; the existing CAN case covers flight status only.
- KFSW-FWU-016 (software): fwu_compatibility.test_authenticated_device_class: define and enforce signed vendor/model/hardware/software class matching, then reject a valid signature for another class. Slot bounds and a Golden reset vector are insufficient.
- KFSW-FWU-016 (physical): Fwu / Signed Incompatible Device Class Is Rejected: present same-key images for a different model and hardware/software revision and prove no invocation. Compatibility policy is not implemented.
- KFSW-FWU-017 (software): fwu_auth.test_signed_role_and_destination: define signed flight/Golden role and destination checks, then reject a correctly signed cross-role candidate; Golden vector checks cover only part of this obligation.
- KFSW-FWU-017 (physical): Fwu / Signed Cross Role Image Cannot Be Installed: try both flight-as-Golden and Golden-as-flight through FTP/lite and prove refusal before invocation.
- KFSW-FWU-018 (software): fwu_authority.test_actor_proof_bound_to_operation: define authenticated actor-to-right binding and reject spoofed node/ingress claims; the node PIN does not prove identity.
- KFSW-FWU-018 (physical): Fwu / Spoofed Actor Cannot Exercise Update Rights: send the same node address on allowed/denied links with absent or invalid cryptographic proof; prove refusal. General actor-proof enforcement is not implemented.
- KFSW-FWU-019 (software): fwu_confidentiality.test_recipient_encrypted_payload: define encrypted-image/key handling and test wrong-recipient refusal; the selected full-image path has no encrypted-payload support.
- KFSW-FWU-019 (physical): Fwu / Encrypted Payload Is Readable Only By Intended Recipient: capture both update transports and test a wrong recipient/key; radio link encryption alone is not end-to-end payload confidentiality.
- KFSW-FWU-020 (software): fwu_confidentiality.test_protected_metadata: define sensitive metadata and require its encrypted transport/envelope; generic CSP update metadata is not confidential by default.
- KFSW-FWU-020 (physical): Fwu / Sensitive Metadata Is Confidential On Both Links: inspect CAN and UART/KISS captures and reject an unprotected metadata exchange.
- KFSW-FWU-021 (software): mcuboot_auth.test_authenticated_unused_slot_space: define coverage of the unused partition tail and reject extra unsigned data. The stored-transfer digest and MCUboot signed-image digest do not cover all unused partition space.
- KFSW-FWU-021 (physical): Boot / Unsigned Bytes After Image Are Rejected: alter unused executable partition bytes after a valid signed image and verify the chosen complete-region protection. No accepted alternative is recorded.
- KFSW-FWU-022 (software): fwu_reporting.test_authenticated_confidential_status: enforce report-channel security and reject plaintext, forged and replayed status; generic CSP status does not establish this protection.
- KFSW-FWU-022 (physical): Fwu / Status Cannot Be Read Or Forged On Either Link: capture and modify status traffic over CAN and UART/KISS and prove confidentiality and authentication.
- KFSW-FWU-023 (software): fwu_keys.test_authorized_rotation_and_revocation: define trusted key replacement/delegation, then reject revoked and unauthorized delegates. The selected boot/Golden validators use build-time public keys.
- KFSW-FWU-023 (physical): Fwu / Authorized Key Rotation Rejects Old And Foreign Keys: provision a delegate, rotate it and verify post-reset acceptance/refusal without losing recovery.
- KFSW-FWU-024 (software): fwu_package.test_predeployment_description_and_checks: define package metadata and an offline check of signer, class, role, size and intended actions; reject mismatches before upload. Release evidence tests do not establish this boot/update obligation.
- KFSW-FWU-025 (software): fwu_auth.test_metadata_immutable_until_use: define isolation/revalidation against another task, debugger or direct flash writer; session ownership and read-only files do not protect every mutation path.
- KFSW-FWU-025 (physical): Fwu / Metadata Tamper Between Verify And Use Cannot Execute: inject changed authenticated metadata after verification and prove refusal or enforced isolation.

## Limits and later physical execution

| Evidence | Limit |
| --- | --- |
| Hook tests | Mock `boot_go` and `bootutil_img_validate`. They verify selection, ordering and failure policy. They do not verify MCUboot cryptography or real swap resumption. |
| Golden replacement tests | Exercise real signatures. They do not prove the boot hook's real validation path. |
| MCUboot signed-image digest | Does not cover all unused partition bytes. |
| CRC and unsigned transfer digest | Prove neither signer identity nor actor rights. The node PIN is a separate control. |
| Image bounds and Golden's reset vector | Do not establish general device compatibility. |
| `tests/hil/mcuboot/` and `tests/hil/golden-*.sh` | Supporting references only. `tests/hil/mcuboot/rollback.sh` is not a Robot case. |
| CAN interruption Robot case | Resets during staging erase and write only. MCUboot swapping is not interrupted. |
| Hosted lossy-link Robot cases | Establish software exchange over a PTY bridge. They do not establish physical CAN or RF performance. |

**Warning. Golden replacement** can lose Golden during the erase/body/header
window. Confirmed flight is the only fallback, and replacement is not atomic if
flight is corrupted at the same time. It requires `CONFIG_KFSW_GOLDEN_UPDATE=y`.
Its unit suite is `kfsw.services.golden_update`. The flight CAN fixture does not
cover it.

**Hosted staging** runs with MCUboot disabled. It cannot execute, confirm or
revert a candidate, spend boot attempts or resume an interrupted swap, so
KFSW-BOOT-004/006/012 gain no evidence from it. Its resets happen between flash
operations and do not cover power loss during a flash pulse.

**Bench acceptance** needs separate authorization. Use the
[existing NUCLEO FWU fixture](https://github.com/dgonzalez97/k-fsw/blob/2399dd22778851905491f4ca5f62020e83833057/tests/hil/fwu/README.md).

1. Have a person confirm the wiring. Use by-id console identity, CAN at
   500 kbit/s and a separate UART/KISS link.
2. Check normal and Golden compositions.
3. Record image/configuration hashes, the effective routes read from the node,
   both transport counters, bidirectional pings, candidate identity, confirmation
   state, boot budget/reason and Golden entry count.
4. Preserve local bench inputs.

Validate the traceability data and tooling from the workspace root.

```bash
./.venv/bin/python k-fsw/tools/requirement_trace.py
./.venv/bin/python k-fsw/tools/requirement_trace.py k-fsw/tests/requirements/boot-update/requirements.json
./.venv/bin/python k-fsw/tests/requirements-test.py
./k-fsw/tools/ci/quality.sh
./k-fsw/tools/ci/docs.sh
```

The quality stage checks the schema, test paths, test declarations and Robot tags
in the release and boot/update manifests. It does not run the referenced firmware
or physical tests.
