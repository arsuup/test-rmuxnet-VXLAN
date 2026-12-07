# Forks and renames

this tree is open and gpl, so use it. but a lot of the "new" ps4 kernels going around are this tree with the name changed. what they add on top are "solutions", not fixes. their "drivers" are bigger than mine for the same hardware and still lean on timers, sleeps and polling to get anything working. below is whats inside them. the flawless and KHEOPS kernels are in [KHEOPS.md](KHEOPS.md).

## Kali for PS4 and PS4 Multiboot (blue0x1)

- the bzImage is the sony-jaguar-devs 7.0-Clean tree, most of its ps4 commits are mine
- LOCALVERSION changed from -Strawberry to -kali-ps4, btf turned off
- the only kernel side "solution" is an hdmi keepalive daemon. it writes raw icc from userspace without the bridge mutex, writes the whole mute register instead of a mask, polls every 2 s forever and only checks for one gpu id. the kernel already handles the bridge, so the daemon is not needed
- no credit in either readme

## PS4 Archlinux Baikal (rtyker)

- the build script pulls my baikal/7.0.8-Stable branch. the version string is still 7.0.8-Strawberry
- the whole baikal bringup in that base is mine
- his forum post says "vanilla + patches". the readme credits other people but not the kernel

his "fixes" on top:

- ahci: a 1 ms hrtimer that polls every port forever, started on both ahci functions. the lost interrupt is still lost
- s5: sends the power off, then sleeps 5 s with three `pr_emerg` lines in portuguese ("aguardando corte de energia")
- bridge: an old `#if 0 /* No idea. DP stuff probably. This borks */` block flipped to `#if 1`. thats the "bridge now functional" from his forum post
- dp: a forced 2.7 gbit link. his own readme says clock recovery still fails on every modeset
- ethernet: his `mts.c` "driver" is much bigger than my whole mts driver, full of log spam, portuguese log strings ("Configurando MAC speed") and `mdelay` busy waits. his readme marks it partial, the phy never leaves power down. the one that works is a second "driver" (mtsx) with no interrupts, it polls every 1 ms and cant be unloaded once the link is up. mine runs on interrupts at full gigabit
- a `/proc/ps4_icc` file that sends raw icc commands from userspace, built into the release kernel, plus a dp debug patch in atombios_dp.c
- portuguese error strings all over the new "drivers" ("prep_dma_memcpy falhou", "Timeout esperando conclusão DMA")
- dead patches (sky2, stmmac) still in the applied list

update nov 19, his forum post now says "The HDMI black screen is fixed":

- the new hdmi events patch is my hotplug code from nov 6. same icc service 0x10, same 5/4 command to turn the events on, same function names (`ps4_bridge_set_event_control`, `ps4_bridge_events_start`, `ps4_bridge_events_stop`, `ps4_bridge_hdmi_event`), same error string "failed to enable hdmi events"
- his own backlog names the source. its a commit in the caramel copy, and that commit is mine with my name on it
- the forced modeset after a replug is from striker91n. his backlog names that too
- he wrote it the night before the post. the readme and release notes still credit nobody for it

## Caramel 7.3.4 (HackSucks)

- a public github copy of this tree from nov 15. my readme already said not to base a kernel on it and call it your own
- the main commit is "Rename build branding to Caramel". LOCALVERSION -Strawberry becomes -Caramel, my boot banner is swapped for a Caramel one, the ci is renamed
- he deleted AGENTS.md. his commit says Caramel "sets its own" terms
- his own additions: a boot colour option for the led, the tux boot logo, ci files
- the rest on top is other peoples patches (bore scheduler, zen and xanmod tweaks)
- when i push new commits to 7.3.4 he picks them over
- he tested it on one belize 2 slim. aeolia and baikal "no results yet", and he still ships it as a release
- he kept the authors on my commits, thats fine

## linux-psx (meerzulee)

- the baikal internal hdd patch says "Use the current rmux implementation" and links my commit. the author on the patch is "PS4 Linux Baikal Port", not me
- the 7.2 series header says "Compile-tested only"
- the patches are a trial and error log. the subjects are numbered attempts: "v20 skip DP link training", "v22 default to VIC 16 + permissive mode_valid", "v24 mode_fixup forces 1080p60", "v31 remove bridge_disable to keep HDMI signal", "v32 msleep(500) at bridge_enable", "v47 floor dp_clock", "v49 clobber dp_extclk", "v59 skip TX DISABLE", "v60 also skip TX ENABLE"
- so the display is forced to 1080p60, link training is skipped and the bridge is never turned off
- icc runs on a polling fallback
- ethernet: a "driver" bigger than mine with no interrupt. it polls the hardware every 1 ms with a timer, and once the interface is up its dma memory is kept for good ("retained=1" in its own log line)
- the internal hdd "fix" is an optional completion poll timer. the patch itself calls it "a bring-up workaround, not a replacement for the missing interrupt path", tested on one boot

## ps4-linux-7.3 (striker91n)

tldr: stole my shit. n its still my shit lol

- the first commit is my 7.1.7 aeolia belize release on top of 7.3. every ps4 file in it is byte for byte the same as my release tag
- the whole history is squashed into one commit by "kernel-port@localhost". every author is gone, mine, feeRnt and crashniels
- he kept the strawberry name, the banner and my readme, which still talks about 7.0-Stable and my `rmux/*` branches
- his older ps4-linux-kernal is a fork of my aeolia-belize/7.0.8-Stable with his commits on top
- his own work: 7.3 build fixes, a retry loop added to my liverpool_clk "driver", mute and mode changes in the bridge, a dp retrain and a forced modeset after hdmi replug
- that forced modeset is the second half of rtyker's hdmi "fix". the first half is my icc event code
