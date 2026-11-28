#!/usr/bin/env python3
# -*- coding: utf-8 -*-
import os

SAMPLES = [
    "normal input",
    "../../etc/passwd",                                 # Path traversal
    "<script>alert('xss')</script>",                    # XSS
    "GET /index.php?id=1' OR '1'='1 HTTP/1.1",          # SQL injection
    "GET /download?file=../../../etc/shadow HTTP/1.1",  # Path traversal
    "POST /comment text=<script>steal()</script>",      # XSS
    "login=user' OR '1'='1--",                          # SQL injection
    "/api/user?name=admin&page=2",                      # нормальный
    "/static/js/app.js",                                # нормальный
    "/etc/passwd",                                      # негативный: нет "../"
    "<img src=x onerror=alert(1)>",                     # негативный: нет "<script>"
    "query=SELECT * FROM users",                        # негативный: нет SQL-инъекции
]


def main():
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "input.txt")
    with open(out, "w", encoding="utf-8") as f:
        f.write("\n".join(SAMPLES) + "\n")
    print("%s: %d строк" % (out, len(SAMPLES)))


if __name__ == "__main__":
    main()
