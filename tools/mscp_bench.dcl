$! SPDX-License-Identifier: Apache-2.0
$! Created by mlevitin & Codex.
$! Install as SYS$LOGIN:MSCP_BENCH.COM on each client.
$! Arguments: action directory run producer records file-tag
$ on warning then goto failed
$ if p1 .eqs. "IDENT" then goto ident
$ prefix = "MB_" + p3 + "_" + p4
$ local = "SYS$LOGIN:" + prefix + "_" + f$getsyi("NODENAME")
$ reference = local + ".REF"
$ target = p2 + prefix + "_" + p6 + ".DAT"
$ if p1 .eqs. "BUILD" then goto build
$ if p1 .eqs. "WRITE" then goto put
$ if p1 .eqs. "READ" then goto get
$ if p1 .eqs. "VERIFY" then goto compare
$ goto failed
$ ident:
$ write sys$output "MB_NODE ",f$getsyi("NODENAME")," ",f$getsyi("ARCH_NAME")," ",f$getsyi("VERSION")
$ write sys$output "MB_VOLUME ",f$getdvi(p2,"VOLNAM")," ",f$getdvi(p2,"FREEBLOCKS")
$ goto done
$ build:
$ if f$search(reference) .nes. "" then goto failed
$ open/write mbraw 'reference'
$ close mbraw
$ set file/attributes=(rfm:fix,lrl:512,mrs:512,rat:none) 'reference';1
$ open/append mbraw 'reference';1
$ pad = "0123456789ABCDEF"
$ more:
$ pad = pad + pad
$ if f$length(pad) .lt. 128 then goto more
$ i = 1
$ loop:
$ head = f$fao("!AS-!8ZL-",prefix,i)
$ write mbraw head,pad,pad,pad,f$extract(0,128-f$length(head),pad)
$ i = i + 1
$ if i .le. f$integer(p5) then goto loop
$ close mbraw
$ if f$file_attributes(reference,"EOF") .ne. f$integer(p5) then goto failed
$ goto done
$ put:
$ if f$search(target) .nes. "" then goto failed
$ copy 'reference';1 'target';1
$ goto done
$ get:
$ copy 'target';1 NL:
$ goto done
$ compare:
$ differences/output=NL: 'reference';1 'target';1
$ if $severity .ne. 1 then goto failed
$ done:
$ write sys$output "MB_OK ",p1," ",p3," ",p4," ",p6
$ exit 1
$ failed:
$ set noon
$ if f$trnlnm("MBRAW") .nes. "" then close mbraw
$ write sys$output "MB_FAILED ",p1," ",p3," ",p4," ",p6
$ exit 2
