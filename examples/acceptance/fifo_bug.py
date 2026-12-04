#!/usr/bin/env python3
"""Teaching peer with exactly one intentional error in the price-time rule."""
import sys

sys.dont_write_bytecode = True
from python_engine import Book, serve


class Requeue(Book):
    def partial_fill(self, maker, seq):
        maker["priority"] = seq  # BUG: move the partially filled order behind its peers.


if __name__ == "__main__":
    serve(Requeue())
