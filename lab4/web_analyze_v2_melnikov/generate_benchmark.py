"""Размеченный учебный набор для трёх исходных сигнатур, не реальные HTTP-запросы."""
from pathlib import Path
import random
import string

SAMPLES = [
    (b'normal input', 0), (b'', 0), (b'/etc/passwd', 0),
    (b'query=SELECT * FROM users', 0), (b"' OR '1'='", 0), (b"' OR '1'='2", 0), (b'/static/js/app.js', 0),
    (b'hello\x00world', 0), (b'<scr\x00ipt>', 0), (b'..\x00/', 0),
    (b'../../etc/passwd', 1), (b'file=../config', 1),
    (b'ok\x00../../etc/shadow', 1), (b'a'*256+b'../file', 1),
    (b"<script>alert('xss')</script>", 2), (b'\x00<script>', 2),
    (b'comment=<script>test()</script>', 2), (b'a'*512+b'<script>', 2),
    (b"login=user' OR '1'='1--", 3), (b"\x00' OR '1'='1", 3),
    (b"id=1' OR '1'='1", 3), (b"../<script>' OR '1'='1", 3),
]

def main():
    rng = random.Random(42)
    # Метка берётся из примера. Буквенно-цифровое окружение меняет длину и место совпадения.
    rows = []
    alphabet = string.ascii_letters + string.digits
    for i in range(100_000):
        sample, label = SAMPLES[i % len(SAMPLES)]
        if i < len(SAMPLES):
            rows.append((sample, label))
            continue
        prefix = ''.join(rng.choices(alphabet, k=rng.randrange(65))).encode()
        suffix = ''.join(rng.choices(alphabet, k=rng.randrange(33))).encode()
        rows.append((prefix + b':' + sample + b':' + suffix, label))
    rng.shuffle(rows)
    Path('benchmark.txt').write_bytes(b''.join(s+b'\n' for s,_ in rows))
    Path('labels.txt').write_text(''.join(str(label)+'\n' for _,label in rows))
    print('100000 rows; labels 0=None, 1=Path traversal, 2=XSS, 3=SQL injection')

if __name__ == '__main__':
    main()
