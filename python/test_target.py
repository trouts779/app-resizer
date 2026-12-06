"""A window that refuses to go below 800x600, to check the bypass works.

1. python test_target.py          (a window titled "MinSize Test" opens)
2. python resize_core.py resize python 400x300 0,0
   A plain drag cannot shrink it below 800x600; App Resizer should.
"""
import tkinter as tk

root = tk.Tk()
root.title("MinSize Test")
root.minsize(800, 600)  # Tk answers WM_GETMINMAXINFO with this on Windows
label = tk.Label(root, font=("Segoe UI", 14))
label.pack(expand=True, fill="both")


def show(_=None):
    label.config(text=f"min 800x600\nnow {root.winfo_width()}x{root.winfo_height()}")


root.bind("<Configure>", show)
root.mainloop()
