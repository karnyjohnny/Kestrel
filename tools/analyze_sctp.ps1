param(
    [string]$Pcap = 'captures\keys.pcapng',
    [string]$Keys = 'kobuz_debug\dtls_keys.txt'
)

# Odszyfrowuje DTLS kluczem wyeksportowanym przez kobuza (SSLKEYLOGFILE)
# i wypisuje ramki SCTP. Dzieki temu widac kto wyslal pierwszy INIT
# i czy rig odpowiedzial INIT_ACK.
tshark -r $Pcap -o "tls.keylog_file:$Keys" -Y sctp -T fields `
    -e frame.number -e frame.time_relative -e ip.src -e udp.srcport -e udp.dstport `
    -e sctp.src_port -e sctp.dst_port -e sctp.chunk_type
