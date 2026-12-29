! Thin CCPP cap: scientific calculations remain in the existing CECE kernel.
module cece_native_example_driver
  use iso_c_binding, only: c_double
  use machine, only: kind_phys
  use cece_scheme_bindings, only: evaluate_scheme
  implicit none
  private
  public :: cece_native_example_driver_register, cece_native_example_driver_init, cece_native_example_driver_run, cece_native_example_driver_final
contains
  !> \section arg_table_cece_native_example_driver_init Argument Table
  !! \htmlinclude arg_table_cece_native_example_driver_init.html
  subroutine cece_native_example_driver_init(errmsg, errflg)
    character(len=*), intent(out) :: errmsg
    integer, intent(out) :: errflg
    errmsg = ''
    errflg = 0
  end subroutine
  !> \section arg_table_cece_native_example_driver_final Argument Table
  !! \htmlinclude arg_table_cece_native_example_driver_final.html
  subroutine cece_native_example_driver_final(errmsg, errflg)
    character(len=*), intent(out) :: errmsg
    integer, intent(out) :: errflg
    ! Kokkos belongs to the application, not individual scheme finalizers.
    errmsg = ''
    errflg = 0
  end subroutine
  !> @brief Register this fixed emission-flux interface (no prognostic constituents).
  !> \section arg_table_cece_native_example_driver_register Argument Table
  !! \htmlinclude arg_table_cece_native_example_driver_register.html
  subroutine cece_native_example_driver_register(errmsg,errflg)
    character(len=*), intent(out) :: errmsg
    integer, intent(out) :: errflg
    errmsg=''
    errflg=0
  end subroutine
  !> \section arg_table_cece_native_example_driver_run Argument Table
  !! \htmlinclude arg_table_cece_native_example_driver_run.html
  subroutine cece_native_example_driver_run(ncol, time, dt, nlev, base_nox, multiplier, emissions, errmsg, errflg)
    integer, intent(in) :: ncol, nlev
    real(kind_phys), intent(in) :: time, dt, multiplier, base_nox(:,:)
    real(kind_phys), intent(inout) :: emissions(:,:)
    character(len=*), intent(out) :: errmsg
    integer, intent(out) :: errflg
    character(len=128) :: options
    real(c_double), allocatable :: inputs_c(:,:), outputs_c(:,:)
    integer :: alloc_stat
    character(len=256) :: alloc_msg
    if (size(base_nox,1)/=ncol .or. size(base_nox,2)/=nlev .or. &
        size(emissions,1)/=ncol .or. size(emissions,2)/=nlev) then
      errmsg='CECE native example shape mismatch'
      errflg=1
      return
    end if
    write(options,'(a,es25.16e3)') 'multiplier: ',multiplier
    allocate(inputs_c(ncol*nlev,1),outputs_c(ncol*nlev,1),stat=alloc_stat,errmsg=alloc_msg)
    if (alloc_stat/=0) then
      errmsg='CECE native example staging allocation failed: '//trim(alloc_msg)
      errflg=1
      return
    end if
    inputs_c(:,1)=real(reshape(base_nox,[ncol*nlev]),c_double)
    outputs_c=0.0_c_double
    call evaluate_scheme('native_example',trim(options),ncol,nlev,nlev, &
        ['base_anthropogenic_nox'],inputs_c,['nox'],outputs_c, &
        real(time,c_double),real(dt,c_double),errmsg,errflg)
    if (errflg==0) emissions=reshape(real(outputs_c(:,1),kind_phys),[ncol,nlev])
    deallocate(inputs_c,outputs_c)
  end subroutine
end module
