# Read chronological kernel log lines and optional ioreg output.
function report() {
    if (!last) return
    print "Last recorded event: " last
    if (failure) print "First failure: " failure
    if (gfx) print "GFX completion: " gfx
    if (sdma) print "SDMA completion: " sdma
    if (state == "ready" && (stage == "engines" || stage == "recovery") && !gfx)
        print "GFX completion unconfirmed in this log window."
    if (state == "begin") print "No completion recorded. Check the panic report and log capture window."
    if (state == "waiting") print "Firmware pending. Check the firmware upload log."
    if (state == "degraded") print "Discovery incomplete. Check the IP table and MMHUB."
    if (state == "ready" && stage == "pci-only") print "Safe probe only. No engines started."
    if (retained) print "Shutdown incomplete. DMA resources retained."
}
/RDNA3: BOOT seq=[0-9]+ / {
    sub(/^.*RDNA3: BOOT /, "")
    if ($1 == "seq=1") {
        report()
        failure = retained = gfx = sdma = ""
    }
    last = $0
    stage = substr($3, 7)
    state = substr($4, 7)
    if (stage == "recovery-stop") gfx = sdma = ""
    if (state == "failed" && !failure) failure = $0
    if (state == "warning" || state == "polling") print "Warning: " $0
    next
}
/RDNA3: BOOT fence=(gfx|sdma) / {
    sub(/^.*RDNA3: BOOT /, "")
    valid = ($2 ~ /^value=[1-9][0-9]*$/ && $3 == "rc=0")
    if ($1 == "fence=gfx") gfx = valid ? $2 : ""
    else sdma = valid ? $2 : ""
}
/RDNA3: BOOT cleanup=retained/ { retained = 1 }
/"RDNA3(Boot[A-Za-z]+|CleanupIncomplete|Mode)"[ 	]*=/ {
    sub(/^[^"]*/, "")
    registry = registry "  " $0 "\n"
}
END {
    report()
    if (!last) print "No boot events in the selected log window."
    if (registry) printf "Current IORegistry properties:\n%s", registry
    if (!last && !registry) print "Driver state unknown. Check kext loading and log access."
}
