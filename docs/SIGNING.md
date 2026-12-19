# Signing the Windows build

Unsigned programs make Windows SmartScreen say "Windows protected your PC", and antivirus programs such as
Norton are quicker to quarantine them. A code-signing certificate fixes most of that.

## Getting a certificate

Code-signing certificates are sold to a person or a company after an identity check. The usual choices:

- **Individual (OV) certificate** from a reseller (for example Certum, Sectigo/Comodo, SSL.com). Roughly US$70-300
  a year. Since 2023 these come on a USB token or a cloud signing service, not as a plain file, so check which one
  you get. Certum's "Open Source Code Signing" certificate is the cheapest for open-source authors.
- **Azure Trusted Signing** (Microsoft's own service), about US$10 a month, for individuals in the US and Canada
  with 3 years of verifiable history.

SmartScreen also learns a program's reputation from downloads, so the warning can still show for the first
few weeks after signing.

## Signing a build

`build-windows.sh` signs `FlexSkim.exe` and the installer when these are set:

```
SIGN_PFX=/path/to/certificate.pfx SIGN_PASS='its password' sh build-windows.sh
```

It uses `osslsigncode` (SHA-256, time-stamped by `http://timestamp.digicert.com`; set `SIGN_TS` for another
time-stamp server). For a certificate on a USB token or a cloud service, sign the two files on Windows with that
vendor's tool or `signtool` instead, after the build:

```
signtool sign /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 /a FlexSkim.exe
```

Sign `FlexSkim.exe` before it goes into the zip and the installer, then sign the installer itself.
