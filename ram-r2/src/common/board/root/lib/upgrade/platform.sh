# SPDX-License-Identifier: GPL-2.0-only
# RAM-only image. No block device, boot partition or flash layout is assumed.
platform_check_image() {
	echo 'SBE1V1K RAM test does not support upgrades.' >&2
	return 1
}
platform_do_upgrade() { return 1; }
platform_copy_config() { return 1; }
