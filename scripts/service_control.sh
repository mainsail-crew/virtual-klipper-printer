#!/bin/bash

die ()
{
  echo "$MY_NAME: $1" >&2
  exit 1
}

MY_NAME="${0##*/}"
LOG_FILE="/home/printer/printer_data/logs/service_control.log"
QUEUE_FILE="/tmp/service_control.queue"

PARSED_ARGUMENTS="$(getopt -n "$MY_NAME" -o t:p:a --long type:,property:,all,value,no-legend,plain -- "$@")" || exit $?

eval set -- "$PARSED_ARGUMENTS"
while true; do
  case "$1" in
  -t | --type)
    shift 2
    ;;
  -p | --property)
    IFS="," read -a PROPERTIES <<<$2
    shift 2
    ;;
  -a | --all)
    shift
    ;;
  --value)
    shift
    ;;
  --no-legend)
    shift
    ;;
  --plain)
    shift
    ;;
  --)
    shift
    break
    ;;
  *)
    die "unexpected option: $1 - this should not happen."
    ;;
  esac
done

COMMAND="$1"
shift

UNITS=($@)

case "$COMMAND" in
show)
  for UNIT in "${UNITS[@]}"; do
    PROGRAM="$UNIT"
    # "klipper" is the whole Klipper stack (see list-units), its state is klippy's
    [ "$UNIT" = "klipper" ] && PROGRAM="klipper_klippy"
    UNIT_STATE=$(sudo /usr/bin/supervisorctl status "$PROGRAM" | awk '{print tolower($2)}')

    for PROPERTY in "${PROPERTIES[@]}"; do
      case "$PROPERTY" in
      LoadState)
        echo "loaded"
        ;;
      ActiveState)
        [ "$UNIT_STATE" = "running" ] && echo "active" || echo "inactive"
        ;;
      SubState)
        [ "$UNIT_STATE" = "running" ] && echo "running" || echo "dead"
        ;;
      *)
        echo "unknown"
        ;;
      esac
    done
    echo ""
  done
  ;;

list-units)
  STATUS="$(sudo /usr/bin/supervisorctl status)"
  echo "$STATUS" | awk '{print $1".service\tloaded\t"(tolower($2)=="running"?"active\trunning":"inactive\tdead")"\t"$1" service"}'
  # Moonraker and Mainsail restart Klipper as service "klipper"; there is no program of that
  # name, start/stop/restart below map it to all Klipper programs of the active MCU_TYPE
  echo "$STATUS" | awk '$1=="klipper_klippy" {print "klipper.service\tloaded\t"(tolower($2)=="running"?"active\trunning":"inactive\tdead")"\tklipper service"}'
  ;;

start | stop | restart)
  # Moonraker waits only 2 s for "systemctl start/stop/restart" and reports an error after
  # that, while restarting the Klipper programs takes longer. Hand the action to supervisor
  # in the background (detached, output to LOG_FILE) and return at once. Only the result of
  # the action itself ends up in the log; an unknown program is reported to the caller.
  for UNIT in "${UNITS[@]}"; do
    if [ "$UNIT" = "klipper" ]; then
      # the MCU programs depend on MCU_TYPE, see /bin/start
      if grep -q "^\[program:simulavr\]" /etc/supervisor/conf.d/mcu.conf 2>/dev/null; then
        PROGRAMS=(simulavr klipper_klippy)
      else
        # klipper_mcu first: it exits when the simulator stops, and supervisor would restart it
        PROGRAMS=(klipper_mcu printer_simulator webcam_renderer klipper_klippy)
      fi
    else
      PROGRAMS=("$UNIT")
    fi
    STATUS="$(sudo /usr/bin/supervisorctl status "${PROGRAMS[@]}")"
    RC=$?
    # 0: all running, 3: at least one is stopped, 4: unknown program or supervisord unreachable
    [ "$RC" -eq 0 ] || [ "$RC" -eq 3 ] || die "cannot $COMMAND '$UNIT': $STATUS"
    # Actions are queued in the order of the calls and run one after the other, otherwise a "stop"
    # could overtake a later "start". The caller may be root or printer, so all files are
    # written as root.
    sudo bash -c '
      exec 9>"$1.lock" && flock 9 && echo "${*:2}" >>"$1"
    ' _ "$QUEUE_FILE" "$COMMAND" "${PROGRAMS[@]}" || die "cannot queue $COMMAND '$UNIT'"
    setsid sudo bash -c '
      queue="$1"; log="$2"
      # The action has to run even if the log is not writable
      { : >>"$log"; } 2>/dev/null || log=/dev/null
      exec >>"$log" 2>&1 8>"$queue.worker" 9>"$queue.lock"
      flock 8  # only one worker at a time, it also runs actions queued in the meantime
      while flock 9; mapfile -t jobs <"$queue"; : >"$queue"; flock -u 9; [ "${#jobs[@]}" -gt 0 ]; do
        for job in "${jobs[@]}"; do
          echo "[$(date "+%F %T")] supervisorctl $job"
          /usr/bin/supervisorctl $job
          echo "exit code $?"
        done
      done
    ' _ "$QUEUE_FILE" "$LOG_FILE" </dev/null >/dev/null 2>&1 &
  done
  ;;

*)
  die "unknown command '$COMMAND'"
  ;;
esac

exit 0
