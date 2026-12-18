//! TC4/HiBean ASCII status-line parsing.
//!
//! The firmware answers `READ` with `0,<ET>,<BT>,<heat>,<fan>\r\n`. Channel 1
//! (second field) is ET and channel 2 (third field) is BT; the single bean
//! probe makes ET the `-1.0` sentinel. Over BLE the line may arrive split
//! across notifications, so callers buffer bytes and parse complete lines.

/// The "probe invalid" sentinel used by the TC4 community dialect.
pub const INVALID: f64 = -1.0;

/// One TC4 status sample.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Tc4Status {
    pub et: f64,
    pub bt: f64,
    pub heat: f64,
    pub fan: f64,
}

impl Tc4Status {
    pub const INVALID_STATUS: Tc4Status = Tc4Status {
        et: INVALID,
        bt: INVALID,
        heat: 0.0,
        fan: 0.0,
    };
}

/// Parse a single TC4 status line.
///
/// Returns `None` for comments (`# Active channels set to 2100`), empty lines,
/// and anything that is not a well-formed `0,ET,BT,heat,fan` status record.
/// Extra trailing fields are ignored for forward compatibility.
pub fn parse_status_line(line: &str) -> Option<Tc4Status> {
    let line = line.trim();
    if line.is_empty() || line.starts_with('#') {
        return None;
    }

    let mut fields = line.split(',');
    let seq = fields.next()?.trim();
    if seq != "0" {
        return None;
    }

    let et = parse_number(fields.next()?)?;
    let bt = parse_number(fields.next()?)?;
    let heat = parse_number(fields.next()?)?;
    let fan = parse_number(fields.next()?)?;

    Some(Tc4Status { et, bt, heat, fan })
}

fn parse_number(field: &str) -> Option<f64> {
    field.trim().parse::<f64>().ok()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_status_line() {
        let status = parse_status_line("0,-1.0,204.5,80,55\r").expect("status");
        assert_eq!(
            status,
            Tc4Status {
                et: -1.0,
                bt: 204.5,
                heat: 80.0,
                fan: 55.0
            }
        );
    }

    #[test]
    fn ignores_comments_and_noise() {
        assert!(parse_status_line("# Active channels set to 2100").is_none());
        assert!(parse_status_line("").is_none());
        assert!(parse_status_line("READ").is_none());
        assert!(parse_status_line("1,2,3,4,5").is_none());
    }

    #[test]
    fn rejects_malformed_numbers() {
        assert!(parse_status_line("0,-1.0,abc,0,0").is_none());
        assert!(parse_status_line("0,-1.0,20").is_none());
    }

    #[test]
    fn accepts_extra_fields() {
        let status = parse_status_line("0,-1.0,20.0,0,0,extra").expect("status");
        assert_eq!(status.bt, 20.0);
    }

    #[test]
    fn trims_whitespace() {
        let status = parse_status_line("  0, -1.0, 25.5 , 10 , 20  \n").expect("status");
        assert_eq!(status.bt, 25.5);
        assert_eq!(status.heat, 10.0);
        assert_eq!(status.fan, 20.0);
    }
}
