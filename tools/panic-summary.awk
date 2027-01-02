# Extract only driver markers from text and escaped panicString records.
{
    gsub(/\\n/, "\n")
    count = split($0, lines, "\n")
    for (i = 1; i <= count; i++) {
        line = lines[i]
        if (line ~ /Kernel Extensions in backtrace/) trace = 1
        if (line ~ /last started kext|loaded kexts|Process name|OS version/ || line ~ /^[ \t]*$/) trace = 0
        if (tolower(line) ~ /rdna3driver|navi3darwin/) {
            mentioned = 1
            if (trace) in_trace = 1
        }
        if (match(line, /RDNA3: BOOT seq=[0-9]+ device=0x[0-9A-Fa-f]+ stage=[a-z0-9-]+ state=[a-z-]+ rc=-?[0-9]+/))
            event = substr(line, RSTART, RLENGTH)
    }
}
END {
    print "Supplied panic report (independent of the current boot):"
    if (in_trace) print "Driver mentioned in the kernel extension backtrace. Causation unconfirmed."
    else if (mentioned) print "Driver mentioned outside a recognized backtrace."
    else print "No driver name found."
    print event ? event : "No boot marker in panic report. Last stage unknown."
}
