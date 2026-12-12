# Security policy

## Supported versions

Only the latest release gets security fixes. Fixes are not backported to older versions:
upgrade to the latest release (`pip install -U tokstress`) to get them.

## Reporting a vulnerability

Report vulnerabilities privately at
<https://github.com/nickKyr/tokstress/security/advisories/new>.

**Never report a vulnerability in a public issue, discussion or pull request**: that discloses it
to everyone before a fix exists.

Include:

- the tokstress version (`tokstress --version`) and how it was installed (PyPI wheel, binary from a
  GitHub Release, or built from source);
- the operating system;
- what the vulnerability is and what an attacker could do with it, e.g. read the API key or prompts,
  or crash or take over the machine tokstress runs on;
- the steps to reproduce it: the command, and the server responses that trigger it if it involves a
  malicious server;
- a proof of concept, if you have one.

Leave out real API keys and private prompts.

## What to expect

- An acknowledgement within 7 days.
- An assessment, and a plan for a fix if it is confirmed, within 30 days.
- The fix in a new release, with a GitHub security advisory that credits you unless you'd rather not
  be named. Please keep the vulnerability private until then.
