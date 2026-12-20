from k5test import *
import struct

# Also listen on a UNIX domain sockets for kpasswd.
unix_conf = {'realms': {'$realm': {
    'kdc_listen': '$port0, $testdir/krb5.sock',
    'kadmind_listen': '$port1, $testdir/kadmin.sock',
    'kpasswd_listen': '$port2, $testdir/kpasswd.sock'}}}
realm = K5Realm(create_host=False,get_creds=False, kdc_conf=unix_conf)
realm.start_kadmind()
realm.prep_kadmin()

# Regression test for #9285 (kpasswd server checks auth using
# uncanonicalized target principal name).  Self-service kpasswd should
# fail when using an alias name.
mark('password changing using alias ticket')
realm.run([kadminl, 'alias', 'a', realm.user_princ])
pwinput = password('user') + '\nabcd\nabcd\n'
realm.run([kpasswd, 'a'], input=pwinput, expected_code=2,
          expected_msg='Access denied: Unauthorized request')
realm.run([kadminl, 'delprinc', 'a'])

# Mark a principal as expired and change its password through kinit.
mark('password change via kinit')
realm.run([kadminl, 'modprinc', '-pwexpire', '1 day ago', 'user'])
pwinput = password('user') + '\nabcd\nabcd\n'
realm.run([kinit, realm.user_princ], input=pwinput)

# Regression test for #7868 (preauth options ignored when
# krb5_get_init_creds_password() initiates a password change).  This
# time use the REQUIRES_PWCHANGE bit instead of the password
# expiration time.
mark('password change via kinit with FAST')
realm.run([kadminl, 'modprinc', '+needchange', 'user'])
pwinput = 'abcd\nefgh\nefgh\n'
out, trace = realm.run([kinit, '-T', realm.ccache, realm.user_princ],
                       input=pwinput, return_trace=True)
# Check that FAST was used when getting the kadmin/changepw ticket.
getting_changepw = fast_used_for_changepw = False
for line in trace.splitlines():
    if 'Getting initial credentials for user@' in line:
        getting_changepw_ticket = False
    if 'Setting initial creds service to kadmin/changepw' in line:
        getting_changepw_ticket = True
    if getting_changepw_ticket and 'Using FAST' in line:
        fast_used_for_changepw = True
if not fast_used_for_changepw:
    fail('FAST was not used to get kadmin/changepw ticket')

# Test that passwords specified via kadmin and kpasswd are usable with
# kinit.
mark('password change usability by kinit')
realm.run([kadminl, 'addprinc', '-pw', 'pw1', 'testprinc'])
# Run kpasswd with an active cache to exercise automatic FAST use.
realm.kinit('testprinc', 'pw1')
realm.run([kpasswd, 'testprinc'], input='pw1\npw2\npw2\n')
realm.kinit('testprinc', 'pw2')
realm.run([kdestroy])
realm.run([kpasswd, 'testprinc'], input='pw2\npw3\npw3\n')
realm.kinit('testprinc', 'pw3')
realm.run([kdestroy])
realm.run_kadmin(['cpw', '-pw', 'pw4', 'testprinc'])
realm.kinit('testprinc', 'pw4')
realm.run([kdestroy])
realm.run([kadminl, 'delprinc', 'testprinc'])

# Check that the kpasswd server does not respond to several kinds of
# malformed requests.
mark('malformed packet tests')

def test_noreply(realm, hexreq):
    # Test using TCP so that we can detect the presence or absence of
    # a response without delay.
    a = (hostname, realm.portbase + 2)
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.connect(a)
    req = bytes.fromhex(hexreq)
    tcpreq = struct.pack('>L', len(req)) + req
    s.send(tcpreq)
    if len(s.recv(64)) > 0:
        fail('Server unexpectedly responded to %s' % hexreq)

# Message is shorter than the fixed-length header fields.
test_noreply(realm, '00040001')
# Header length doesn't match request length.
test_noreply(realm, '00060001000000')
# Protocol version is wrong.
test_noreply(realm, '00070002000000')
# AP-REQ length doesn't leave bytes left over for KRB-PRIV.
test_noreply(realm, '00070001000100')
# AP-REQ length is 0.
test_noreply(realm, '00070001000000')
# AP-REQ length is 1 and has wrong initial byte.
test_noreply(realm, '000800010001FF00')
# Try a captured server response with KRB-ERROR (zero-length AP-REP).
test_noreply(realm, '008700010000'
             '7E7F307DA003020105A10302011EA411180F323032363131'
             '31363032333734305AA503020100A60302013CA90D1B0B4B'
             '5242544553542E434F4DAA1D301BA003020101A11430121B'
             '066B61646D696E1B086368616E67657077AC260424000346'
             '61696C65642072656164696E67206170706C69636174696F'
             '6E2072657175657374')

mark('password change over UNIX domain socket')

unix_cli_conf = {'realms': {'$realm': {
    'kdc': '$testdir/krb5.sock',
    'admin_server': '$testdir/kadmin.sock',
    'kpasswd_server': '$testdir/kpasswd.sock'}}}
unix_cli = realm.special_env('unix_cli', False, krb5_conf=unix_cli_conf)

realm.run([kadminl, 'addprinc', '-pw', 'pw1', 'testprinc'])
msgs = ('Sending TCP request to UNIX domain socket',)
realm.run([kpasswd, 'testprinc'], input='pw1\npw2\npw2\n', env=unix_cli,
          expected_trace=msgs)
realm.run([kadminl, 'delprinc', 'testprinc'])

success('Password change tests')
