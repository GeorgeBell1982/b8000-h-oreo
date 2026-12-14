from pathlib import Path
import re
work=Path.cwd()
mapping={'MediaCodec':'MediaCodec','CryptoHal':'CryptoHal','ICrypto':'ICrypto','DrmPlugin':'BridgePlugin'}
for target, actual in mapping.items():
    source=(work/f'compile-{target}.sh').read_text()
    binder_headers = '-Iframeworks/native/libs/binder/include ' if actual == 'BridgePlugin' else ''
    cmd,count=re.subn(r'-MD -MF \S+ -o \S+ \S+\s*$',
        f'{binder_headers}-Wall -Werror -o {work}/{actual}.o {work}/{actual}.cpp\n',source)
    assert count==1
    (work/f'build-{actual}.sh').write_text(cmd)
for module,replacements in {
    'libmediadrm': {'CryptoHal','ICrypto'},
    'libstagefright': {'MediaCodec'},
    'libdrmclearkeyplugin': {'BridgePlugin'}
}.items():
    output='libdrmwidevinebridge' if module=='libdrmclearkeyplugin' else module
    text=(work/f'link-{module}.sh').read_text()
    if module=='libdrmclearkeyplugin':
        text=text.replace('soname,libdrmclearkeyplugin.so','soname,libdrmwidevinebridge.so')
        objects=[str(work/'BridgePlugin.o')]
    else:
        entries=re.findall(r'^    (out/\S+\.o)$',(work/f'query-{module}.txt').read_text(),re.M)
        assert entries
        objects=[str(work/Path(e).name) if Path(e).stem in replacements else e for e in entries]
    rsp=work/f'{output}.rsp'
    rsp.write_text('\n'.join(objects)+'\n')
    cmd,count=re.subn(r'@\S+\.rsp',f'@{rsp}',text,count=1)
    assert count==1
    cmd,count=re.subn(r' -o \S+',f' -o {work}/{output}.so',cmd,count=1)
    assert count==1
    if module=='libdrmclearkeyplugin':
        binder = Path('out/target/product/b8000/obj/SHARED_LIBRARIES/libbinder_intermediates/libbinder.so')
        cmd = f'{cmd.rstrip()} {binder}\n'
    (work/f'build-{output}.sh').write_text(cmd)
