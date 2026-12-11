use crate::daemon::{
    AID_APP_END, AID_APP_START, AID_ROOT, MagiskD, to_app_id, to_user_id,
};
use crate::db::DbArg::Integer;
use crate::db::{MultiuserMode, SqlTable, SqliteResult, SqliteReturn};
use crate::ffi::{DbValues, SuPolicy};
use base::{ResultExt, warn};

impl Default for SuPolicy {
    fn default() -> Self {
        SuPolicy::Deny
    }
}

#[derive(Copy, Clone, Default)]
pub struct RootSettings {
    pub policy: SuPolicy,
    pub log: bool,
    pub notify: bool,
}

impl SqlTable for RootSettings {
    fn on_row(&mut self, columns: &[String], values: &DbValues) {
        for (i, column) in columns.iter().enumerate() {
            let val = values.get_int(i as i32);
            match column.as_str() {
                "policy" => self.policy.repr = val,
                "logging" => self.log = val != 0,
                "notification" => self.notify = val != 0,
                _ => {}
            }
        }
    }
}

struct UidList(Vec<i32>);

impl SqlTable for UidList {
    fn on_row(&mut self, _: &[String], values: &DbValues) {
        self.0.push(values.get_int(0));
    }
}

/// One `policies` row, as needed to re-bind a grant after a uid change.
struct PolicyRow {
    uid: i32,
    package_name: String,
}

impl SqlTable for Vec<PolicyRow> {
    fn on_row(&mut self, columns: &[String], values: &DbValues) {
        let mut uid = -1;
        let mut package_name = String::new();
        for (i, column) in columns.iter().enumerate() {
            match column.as_str() {
                "uid" => uid = values.get_int(i as i32),
                "package_name" => package_name = values.get_text(i as i32).to_string(),
                _ => {}
            }
        }
        if uid >= 0 {
            self.push(PolicyRow { uid, package_name });
        }
    }
}

impl MagiskD {
    pub fn get_root_settings(&self, uid: i32, settings: &mut RootSettings) -> SqliteResult<()> {
        self.db_exec_with_rows(
            "SELECT policy, logging, notification FROM policies \
             WHERE uid=? AND (until=0 OR until>strftime('%s', 'now'))",
            &[Integer(uid as i64)],
            settings,
        )
        .sql_result()
    }

    pub fn prune_su_access(&self) {
        let mut list = UidList(Vec::new());
        if self
            .db_exec_with_rows("SELECT uid FROM policies", &[], &mut list)
            .sql_result()
            .log()
            .is_err()
        {
            return;
        }

        let app_list = match self.get_app_no_list() {
            Some(list) => list,
            None => {
                // The scan was incomplete: treating it as authoritative would
                // revoke the root grant of every app we failed to stat.
                warn!("su: skipping prune, could not enumerate installed apps");
                return;
            }
        };
        let mut rm_uids = Vec::new();

        for uid in list.0 {
            let app_id = to_app_id(uid);
            if (AID_APP_START..=AID_APP_END).contains(&app_id) {
                let app_no = app_id - AID_APP_START;
                if !app_list.contains(app_no as usize) {
                    // The app_id is no longer installed
                    rm_uids.push(uid);
                }
            }
        }

        for uid in rm_uids {
            self.db_exec("DELETE FROM policies WHERE uid=?", &[Integer(uid as i64)]);
        }

        self.rebind_drifted_policies();
    }

    /// Keep grants attached to their package when the package's uid changes.
    ///
    /// Two things can go wrong when a grant is keyed on the uid alone:
    ///   - the package is reinstalled and gets a different uid: the grant is
    ///     orphaned and the user silently loses root;
    ///   - the old uid is recycled for a different package: that unrelated app
    ///     silently inherits root.
    ///
    /// Both are fixed by recording the package name with the grant and moving
    /// the row to the package's current uid on every boot. Rows without a
    /// package name (legacy, or system uids that own no package) are left alone.
    fn rebind_drifted_policies(&self) {
        let mut rows: Vec<PolicyRow> = Vec::new();
        if self
            .db_exec_with_rows(
                "SELECT uid, package_name FROM policies WHERE package_name != ''",
                &[],
                &mut rows,
            )
            .sql_result()
            .log()
            .is_err()
        {
            return;
        }

        for row in rows {
            let current_uid = crate::package::resolve_package_uid(&row.package_name);

            // A uid that now belongs to a different package must lose the grant
            // immediately: otherwise the recycled uid silently inherits root.
            if let Some(owner) = crate::package::get_package_name_for_uid(row.uid)
                && owner != row.package_name
            {
                warn!(
                    "su: uid {} now belongs to {}, dropping stale grant for {}",
                    row.uid, owner, row.package_name
                );
                self.db_exec("DELETE FROM policies WHERE uid=?", &[Integer(row.uid as i64)]);
                continue;
            }

            let Some(current_uid) = current_uid else {
                // The package is gone or the mapping is unreadable. Leave the
                // row alone: guessing here would revoke a live grant.
                continue;
            };
            if current_uid == row.uid {
                continue;
            }

            // Move the row to the package's current uid first: the REPLACE
            // reads the old row, so it has to run before the DELETE. REPLACE
            // also keeps the primary key unique if a stale row already sits on
            // the new uid.
            self.db_exec(
                "REPLACE INTO policies (uid, policy, until, logging, notification, package_name) \
                 SELECT ?, policy, until, logging, notification, package_name FROM policies \
                 WHERE uid=?",
                &[Integer(current_uid as i64), Integer(row.uid as i64)],
            );
            self.db_exec("DELETE FROM policies WHERE uid=?", &[Integer(row.uid as i64)]);
            warn!(
                "su: re-bound grant for {} from uid {} to {}",
                row.package_name, row.uid, current_uid
            );
        }
    }

    pub fn uid_granted_root(&self, mut uid: i32) -> bool {
        if uid == AID_ROOT {
            return true;
        }

        let cfg = match self.get_db_settings().log() {
            Ok(cfg) => cfg,
            Err(_) => return false,
        };

        // Check multiuser settings
        match cfg.multiuser_mode {
            MultiuserMode::OwnerOnly if to_user_id(uid) != 0 => return false,
            MultiuserMode::OwnerManaged => uid = to_app_id(uid),
            _ => {}
        }
        if to_app_id(uid) < AID_APP_START {
            uid = to_app_id(uid);
        }

        // Keep Zygisk's ProcessGrantedRoot flag consistent with the native
        // allowlist gate in su/daemon.rs::get_su_info(). The C++ side keeps
        // shell/root/manager exempt.
        if !crate::ffi::allowlist_contains_uid(uid) {
            return false;
        }

        let mut granted = false;
        let mut output_fn =
            |_: &[String], values: &DbValues| granted = values.get_int(0) == SuPolicy::Allow.repr;
        self.db_exec_with_rows(
            "SELECT policy FROM policies WHERE uid=? AND (until=0 OR until>strftime('%s', 'now'))",
            &[Integer(uid as i64)],
            &mut output_fn,
        );

        granted
    }
}
