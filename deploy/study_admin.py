#!/usr/bin/env python3
"""Small admin tasks on the Split database for the user study.

Run on the server as root, ideally with the split container stopped:

  python3 deploy/study_admin.py DB rename-groups "Dinner with Miha and Jack" "Friends"
  python3 deploy/study_admin.py DB delete-users p01 p02 ...
  python3 deploy/study_admin.py DB delete-users --prefix p
  python3 deploy/study_admin.py DB list-users

DB is the path to split.db. With docker compose it lives in the volume:
  $(docker volume inspect deploy_split-data -f '{{.Mountpoint}}')/split.db

delete-users removes each user together with every expense they paid,
every charge and payment they are part of, and their friendships,
group memberships and sessions. Groups left with no members are removed.
It cannot be undone, so it makes a backup copy of the database first.
"""
import shutil
import sqlite3
import sys
import time


def connect(path):
    db = sqlite3.connect(path)
    db.execute("PRAGMA foreign_keys = ON")
    return db


def backup(path):
    dest = f"{path}.bak-{time.strftime('%Y%m%d-%H%M%S')}"
    shutil.copy2(path, dest)
    print(f"backup: {dest}")


def rename_groups(db, old, new):
    n = db.execute("UPDATE groups SET name = ? WHERE name = ?", (new, old)).rowcount
    print(f"renamed {n} group(s) from {old!r} to {new!r}")


def delete_users(db, names):
    for name in names:
        row = db.execute("SELECT id FROM users WHERE username = ?", (name,)).fetchone()
        if not row:
            print(f"skipped {name} (no such user)")
            continue
        uid = row[0]
        # Remove what points at the user with ON DELETE RESTRICT first.
        db.execute("DELETE FROM bills WHERE payer_id = ?", (uid,))
        db.execute("DELETE FROM charges WHERE lender_id = ? OR borrower_id = ?", (uid, uid))
        db.execute("DELETE FROM transfers WHERE from_user_id = ? OR to_user_id = ?", (uid, uid))
        db.execute("DELETE FROM bill_shares WHERE user_id = ?", (uid,))
        db.execute("DELETE FROM item_claims WHERE user_id = ?", (uid,))
        db.execute("DELETE FROM users WHERE id = ?", (uid,))
        print(f"deleted {name}")
    n = db.execute(
        "DELETE FROM groups WHERE id NOT IN (SELECT DISTINCT group_id FROM group_members)"
    ).rowcount
    print(f"removed {n} empty group(s)")


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    path, cmd, args = sys.argv[1], sys.argv[2], sys.argv[3:]
    db = connect(path)

    if cmd == "list-users":
        for uid, name in db.execute("SELECT id, username FROM users ORDER BY username"):
            print(uid, name)
        return

    if cmd == "rename-groups" and len(args) == 2:
        backup(path)
        with db:
            rename_groups(db, args[0], args[1])
    elif cmd == "delete-users" and args:
        if args[0] == "--prefix" and len(args) == 2:
            prefix = args[1]
            names = [r[0] for r in db.execute(
                "SELECT username FROM users WHERE username GLOB ? ORDER BY username",
                (prefix + "[0-9][0-9]",))]
        else:
            names = args
        if not names:
            print("no matching users")
            return
        print("will delete: " + ", ".join(names))
        if input("type yes to continue: ").strip() != "yes":
            print("cancelled")
            return
        backup(path)
        with db:
            delete_users(db, names)
    else:
        print(__doc__)
        sys.exit(1)


if __name__ == "__main__":
    main()
